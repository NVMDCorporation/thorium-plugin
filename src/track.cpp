#include "track.h"

#include <algorithm>
#include <cmath>

Found LightTracker::next(const Lens& lens, const Settings& s, int w, int h, const float* rgba, int stride) {
    constexpr int side = 160;
    static const std::shared_ptr<Backend> cpu = makeCpuBackend();
    Params p;
    buildParams(lens, s, w, h, false, p);
    const float longest = float(std::max(w, h));
    const float ex = x_ + vx_, ey = y_ + vy_;       // where it should be by now
    // look further the faster it goes, and the longer it was away
    float reach = first_;
    if (known_) {
        const float speed = std::hypot(vx_ * float(w), vy_ * float(h)) / longest;
        reach = std::min(std::max({0.035f, 3 * like_.radius, 2.5f * speed}) * (1 + 0.05f * float(lost_)), 0.2f);
    }
    Pass q{};
    q.w = q.h = q.outStride = side;
    q.srcStride = stride;
    q.a = std::max(2 * reach * longest / side, 1.0f);
    q.dx = ex * float(w) - 0.5f * side * q.a; q.dy = ey * float(h) - 0.5f * side * q.a;
    q.r = lightFrom(s);
    q.step = 1;
    std::vector<float> cells(size_t(side) * side * 4);
    const Buf in[4] = {const_cast<float*>(rgba), nullptr, nullptr, nullptr};
    cpu->begin(p);
    cpu->run(K_SEEK, in, cells.data(), q);
    cpu->end();

    Lamp want = like_, got;
    want.radius *= longest / q.a;                   // in cells
    Found f = seekLight(cells.data(), side, 0.06f * longest / q.a, got, known_ ? &want : nullptr);
    // what covers it can have bright spots too: to be back it must look more like itself
    if (f.sure < (lost_ && known_ ? 0.6f : 0.35f)) {
        lost_++;
        if (known_) { x_ = ex; y_ = ey; vx_ *= 0.97f; vy_ *= 0.97f; }
        return {x_, y_, 0};
    }
    got.radius *= q.a / longest;
    f.x = (q.dx + f.x * q.a) / float(w); f.y = (q.dy + f.y * q.a) / float(h);
    // half hidden, its middle is not where it seems: that is no place to trust
    const bool whole = !known_ || got.radius > 0.8f * like_.radius;
    if (known_) {
        const float n = float(lost_ + 1), k = seen_ < 2 ? 1.0f : whole ? 0.5f : 0.1f;
        const float back = lost_ ? 0.3f : 1.0f;     // after a gap the way it went before counts more
        vx_ += k * back * ((f.x - ex) / n); vy_ += k * back * ((f.y - ey) / n);
        const float slow = whole ? 0.1f : 0.0f;     // it may grow, dim and change color, slowly
        like_.radius += slow * (got.radius - like_.radius);
        like_.warm += slow * (got.warm - like_.warm);
        like_.bright += slow * (got.bright - like_.bright);
    } else {
        like_ = got;
        known_ = true;
    }
    x_ = f.x; y_ = f.y;
    lost_ = 0; seen_++;
    f.sure = whole ? 1 : 0.5f;
    return f;
}

bool LightTracker::gone() const {
    return lost_ > 72 || (lost_ && (x_ < -0.03f || y_ < -0.03f || x_ > 1.03f || y_ > 1.03f));
}

std::vector<TrackPoint> fewer(const std::vector<TrackPoint>& path, float off) {
    std::vector<TrackPoint> p, out;
    for (auto& a : path) if (a.seen) p.push_back(a);
    if (p.size() < 3) return p;
    std::vector<char> keep(p.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> open{{0, p.size() - 1}};
    while (!open.empty()) {
        const auto [a, b] = open.back();
        open.pop_back();
        float most = off;
        size_t at = 0;
        for (size_t i = a + 1; i < b; i++) {
            const float k = float((p[i].t - p[a].t) / (p[b].t - p[a].t));
            const float d = std::max(std::fabs(p[a].x + k * (p[b].x - p[a].x) - p[i].x), std::fabs(p[a].y + k * (p[b].y - p[a].y) - p[i].y));
            if (d > most) { most = d; at = i; }
        }
        if (at) { keep[at] = 1; open.push_back({a, at}); open.push_back({at, b}); }
    }
    for (size_t i = 0; i < p.size(); i++) if (keep[i]) out.push_back(p[i]);
    return out;
}
