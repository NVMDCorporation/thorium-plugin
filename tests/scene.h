#pragma once
#include <cmath>
#include <vector>
// A dusk scene: gradient, texture, coloured lamps and a skin-toned subject.
inline void makeScene(std::vector<float>& p, std::vector<float>& depth, int w, int h, int stride, int seed = 7) {
    p.assign(size_t(stride) * h * 4, 0.0f);
    depth.assign(size_t(w) * h * 4, 1.0f);
    unsigned r = unsigned(seed) * 2654435761u + 1;
    auto rnd = [&] { r = r * 1664525u + 1013904223u; return float(r >> 8) / 16777216.0f; };
    struct Lamp { float x, y, r, c[3]; } lamps[24];
    for (auto& l : lamps) l = {rnd() * w, rnd() * h, 0.5f + rnd() * w * 0.006f, {0.6f + 0.4f * rnd(), 0.6f + 0.4f * rnd(), 0.6f + 0.4f * rnd()}};
    lamps[0] = {0.8f * w, 0.25f * h, 0.015f * w, {1, 1, 1}};      // one bright enough to flare
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float* o = &p[(size_t(y) * stride + x) * 4];
            float t = float(y) / h, n = 0.08f * std::sin(x * 0.7f) * std::sin(y * 0.9f);
            o[0] = 0.15f + 0.2f * t + n; o[1] = 0.17f + 0.1f * t + n; o[2] = 0.28f + n; o[3] = 1;
            float d = 0.05f + 0.1f * t;
            for (auto& l : lamps)
                if ((x - l.x) * (x - l.x) + (y - l.y) * (y - l.y) < l.r * l.r) for (int c = 0; c < 3; c++) o[c] = l.c[c];
            float ex = (x - 0.5f * w) / (0.09f * w), ey = (y - 0.5f * h) / (0.22f * h);
            if (ex * ex + ey * ey < 1) { o[0] = 0.80f; o[1] = 0.60f; o[2] = 0.48f; d = 0.75f; }
            for (int c = 0; c < 3; c++) depth[(size_t(y) * w + x) * 4 + c] = d;
        }
}
