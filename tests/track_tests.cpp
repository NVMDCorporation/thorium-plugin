// Follows made-up lights through made-up clips.
#include <algorithm>
#include <cmath>
#include <random>
#include <string>

#include "check.h"
#include "track.h"

namespace {

constexpr int W = 960, H = 540;
using Pic = std::vector<float>;

struct Scene {
    std::string name;
    float speed, radius;
    bool row, writing, noise, graded;
    float body;                     // how bright what walks past it is, below 0 = nothing
    int wide;                       // and how wide
    unsigned grain = 7;             // which pattern of grain
};
void disc(Pic& p, float x, float y, float r, float v, float blue) {
    for (int j = std::max(int(y - r - 2), 0); j < std::min(int(y + r + 3), H); j++)
        for (int i = std::max(int(x - r - 2), 0); i < std::min(int(x + r + 3), W); i++) {
            const float k = std::min(std::max(r - std::hypot(i + 0.5f - x, j + 0.5f - y) + 0.5f, 0.0f), 1.0f);
            float* c = &p[(size_t(j) * W + size_t(i)) * 4];
            for (int n = 0; n < 3; n++) c[n] += k * (v * (n == 2 ? blue : 1) - c[n]);
        }
}
void box(Pic& p, int x, int y, int w, int h, float v) {
    for (int j = std::max(y, 0); j < std::min(y + h, H); j++) for (int i = std::max(x, 0); i < std::min(x + w, W); i++)
        for (int n = 0; n < 3; n++) p[(size_t(j) * W + size_t(i)) * 4 + size_t(n)] = v;
}
void where(const Scene& s, int t, float& x, float& y) { x = 150 + s.speed * float(t); y = 200 + 60 * std::sin(0.05f * float(t)); }
constexpr int kMeet = 40;
int bodyAt(const Scene& s, int t) {
    float x, y;
    where(s, kMeet, x, y);
    return int(x + 7 * float(t - kMeet)) - s.wide / 2;
}
Pic frame(const Scene& s, int t) {
    Pic p(size_t(W) * H * 4, s.graded ? 0.12f : 0.05f);
    float x, y;
    where(s, t, x, y);
    const float top = s.graded ? 1.0f : 8.0f;
    if (s.row) { disc(p, x + 110, y, s.radius, top, 0.9f); disc(p, x - 110, y, s.radius, top, 0.9f); }
    if (s.writing) for (int l = 0; l < 3; l++) for (int k = 0; k < 20; k++) { box(p, 100 + k * 38, 150 + l * 80, 7, 40, 0.65f); if (k % 3) box(p, 100 + k * 38, 150 + l * 80 + (k % 2) * 20, 26, 7, 0.65f); }
    disc(p, x, y, s.radius, top, 0.8f);
    if (s.body >= 0) box(p, bodyAt(s, t), 60, s.wide, H, s.body);
    if (s.noise) {
        std::mt19937 dice(unsigned(t) + 1000u * s.grain);
        // not std::normal_distribution: each system's is another one
        auto one = [&] { return (float(dice() >> 8) + 0.5f) / 16777216.0f; };
        auto grain = [&] { const float a = one(), b = one(); return 0.03f * std::sqrt(-2 * std::log(a)) * std::cos(6.2832f * b); };
        for (size_t i = 0; i < p.size(); i++) if (i % 4 < 3) p[i] = std::min(std::max(p[i] + grain(), 0.0f), top);
    }
    return p;
}

}  // namespace

int main() {
    Lens plain;
    plain.id = "plain";
    std::vector<Scene> scenes = {
        {"slow", 1, 9, false, false, false, true, -1, 0},
        {"fast and small", 8, 4, false, false, true, true, -1, 0},
        {"behind somebody", 3, 9, false, false, true, true, 0.03f, 90},
        {"behind a white shirt", 3, 9, false, false, true, true, 0.8f, 90},
        {"behind somebody wide, in a row of the same", 3, 9, true, false, false, true, 0.03f, 90},
        {"over grey writing", 3, 9, false, true, true, true, -1, 0},
        {"far above white", 4, 7, false, false, true, false, 0.02f, 80},
        {"standing still behind somebody", 0, 9, true, false, false, true, 0.03f, 90},
    };
    // not brighter than this: with grain a shirt at 0.9 is as white as the lamp here and there
    for (unsigned n = 1; n <= 10; n++) scenes.push_back({"behind a white shirt, grain " + std::to_string(n), 3, 9, false, false, true, true, 0.8f, 90, n});
    for (const Scene& s : scenes) {
        Settings set;
        set.transfer = s.graded ? 1 : 0;
        float x, y;
        where(s, 0, x, y);
        LightTracker follow(x / W + 0.01f, y / H - 0.01f, 0.08f);
        std::vector<TrackPoint> path;
        float worst = 0, dark = 0;
        int missed = 0, ghosts = 0, hidden = 0;
        for (int t = 0; t < 90; t++) {
            where(s, t, x, y);
            const Pic p = frame(s, t);
            const Found f = follow.next(plain, set, W, H, p.data(), W);
            path.push_back({double(t), f.x, f.y, f.sure >= 1});
            const float off = std::hypot(f.x * W - x, f.y * H - y);
            const float left = float(bodyAt(s, t)), right = left + float(s.wide);
            const bool open = s.body < 0 || x + s.radius < left - 1 || x - s.radius > right + 1, shut = s.body >= 0 && x - s.radius > left + 1 && x + s.radius < right - 1;
            hidden += shut;
            if (open && f.sure <= 0) missed++;
            else if (open) worst = std::max(worst, off);
            if (shut && f.sure > 0) ghosts++;
            if (shut) dark = std::max(dark, off);
        }
        check(missed <= 2 && worst < 2.5f, s.name + ": stays on the light: off by " + std::to_string(worst) + " pixels, missed " + std::to_string(missed));
        check(ghosts == 0 && dark < 45, s.name + ": waits for it while it is covered: " + std::to_string(ghosts) + " of " + std::to_string(hidden) + ", off by " + std::to_string(dark));
        check(s.body < 0 || hidden > 0, s.name + ": something covers it");
        const auto keys = fewer(path);
        float bent = 0;
        for (size_t i = 0, k = 0; i < path.size(); i++) {
            if (path[i].t < keys.front().t || path[i].t > keys.back().t) continue;
            while (k + 2 < keys.size() && keys[k + 1].t < path[i].t) k++;
            const float a = float((path[i].t - keys[k].t) / (keys[k + 1].t - keys[k].t));
            where(s, int(path[i].t), x, y);
            bent = std::max(bent, std::hypot((keys[k].x + a * (keys[k + 1].x - keys[k].x)) * W - x, (keys[k].y + a * (keys[k + 1].y - keys[k].y)) * H - y));
        }
        check(keys.size() < 45 && bent < 15, s.name + ": " + std::to_string(keys.size()) + " keyframes tell the way, off by " + std::to_string(bent));
    }
    {
        LightTracker follow(0.8f, 0.8f, 0.05f);
        const Pic p = frame(scenes[0], 0);
        check(follow.next(plain, Settings(), W, H, p.data(), W).sure == 0, "no light, nothing to follow");
    }
    return report();
}
