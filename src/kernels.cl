// One source for every device. The host wraps this file with a small prefix
// per backend (see backend_*.cpp / .mm) that defines:
//   GLOBAL, PARAMS, FN, F2, F4, and the math names in capitals.
// Pixels are linear light RGB. Alpha carries the signed blur radius in pixels:
// positive behind the focus plane, negative in front of it.

FN float clampf(float x, float a, float b) { return FMIN(FMAX(x, a), b); }
FN int clampi(int x, int a, int b) { return x < a ? a : (x > b ? b : x); }
FN float lerpf(float a, float b, float t) { return a + (b - a) * t; }
FN float smooth(float a, float b, float x) {
    float t = clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
FN float luma(float4 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }
FN float max3(float4 c) { return FMAX(c.x, FMAX(c.y, c.z)); }
FN float finite0(float x) { return (x > -65504.0f && x < 65504.0f) ? x : (x >= 65504.0f ? 65504.0f : 0.0f); }

// ---------------------------------------------------------------- transfer

FN float decode1(float v, int t) {
    if (t == 0) return v;                                             // linear
    // below black, a mirror of the curve above it, or a hint of noise there would weigh far too much
    if (t == 1) return v < 0.0f ? -POW(-v, 2.4f) : POW(v, 2.4f);      // gamma 2.4
    if (t == 2) return v < 0.0f ? -POW(-v, 2.2f) : POW(v, 2.2f);      // gamma 2.2
    if (t == 3) return v <= 0.04045f ? v / 12.92f : POW((v + 0.055f) / 1.055f, 2.4f);
    if (t == 4) return v <= 0.02740668f ? v / 10.44426855f            // DaVinci Intermediate
                       : EXP2(v / 0.07329248f - 7.0f) - 0.0075f;
    if (t == 5) return v > 5.367655f * 0.010591f + 0.092809f          // ARRI LogC3 EI800
                       ? (EXP10((v - 0.385537f) / 0.247190f) - 0.052272f) / 5.555556f
                       : (v - 0.092809f) / 5.367655f;
    if (t == 6) {                                                      // ARRI LogC4
        float a = 2231.82630906769f, b = 0.907135874877819f, c = 0.0928641251221896f;
        float s = 0.113597215315418f, t0 = -0.0180569961199113f;
        return v >= 0.0f ? (EXP2(14.0f * (v - c) / b + 6.0f) - 64.0f) / a : v * s + t0;
    }
    if (t == 7) return v >= 171.2102946929f / 1023.0f                  // S-Log3
                       ? EXP10((v * 1023.0f - 420.0f) / 261.5f) * 0.19f - 0.01f
                       : (v * 1023.0f - 95.0f) * 0.01125f / (171.2102946929f - 95.0f);
    if (t == 8) return v <= 0.155251141552511f                         // ACEScct
                       ? (v - 0.0729055341958355f) / 10.5402377416545f
                       : EXP2(v * 17.52f - 9.72f);
    if (t == 9) return v < 0.181f ? (v - 0.125f) / 5.6f                // V-Log
                       : EXP10((v - 0.598206f) / 0.241514f) - 0.00873f;
    return v;
}

FN float encode1(float x, int t) {
    if (t == 0) return x;
    if (t == 1) return x < 0.0f ? -POW(-x, 1.0f / 2.4f) : POW(x, 1.0f / 2.4f);
    if (t == 2) return x < 0.0f ? -POW(-x, 1.0f / 2.2f) : POW(x, 1.0f / 2.2f);
    if (t == 3) return x <= 0.0031308f ? x * 12.92f : 1.055f * POW(x, 1.0f / 2.4f) - 0.055f;
    if (t == 4) return x <= 0.00262409f ? x * 10.44426855f
                       : (LOG2(x + 0.0075f) + 7.0f) * 0.07329248f;
    if (t == 5) return x > 0.010591f ? 0.247190f * LOG10(5.555556f * x + 0.052272f) + 0.385537f
                       : 5.367655f * x + 0.092809f;
    if (t == 6) {
        float a = 2231.82630906769f, b = 0.907135874877819f, c = 0.0928641251221896f;
        float s = 0.113597215315418f, t0 = -0.0180569961199113f;
        return x >= t0 ? (LOG2(a * x + 64.0f) - 6.0f) / 14.0f * b + c : (x - t0) / s;
    }
    if (t == 7) return x >= 0.01125f ? (420.0f + LOG10((x + 0.01f) / 0.19f) * 261.5f) / 1023.0f
                       : (x * (171.2102946929f - 95.0f) / 0.01125f + 95.0f) / 1023.0f;
    if (t == 8) return x <= 0.0078125f ? 10.5402377416545f * x + 0.0729055341958355f
                       : (LOG2(x) + 9.72f) / 17.52f;
    if (t == 9) return x < 0.01f ? 5.6f * x + 0.125f
                       : 0.241514f * LOG10(x + 0.00873f) + 0.598206f;
    return x;
}

FN float4 decode(float4 c, int t) {
    return F4(decode1(c.x, t), decode1(c.y, t), decode1(c.z, t), c.w);
}
FN float4 encode(float4 c, int t) {
    return F4(encode1(c.x, t), encode1(c.y, t), encode1(c.z, t), c.w);
}

// Clipped highlights carry less light than the scene did. Expanding them before
// the blurs and undoing it afterwards leaves sharp areas untouched.
FN float4 expandHi(float4 c, float t, float k) {
    float m = max3(c);
    if (k <= 0.0f || m <= t) return c;
    float d = m - t;
    float s = (t + d + k * d * d) / m;
    return F4(c.x * s, c.y * s, c.z * s, c.w);
}
FN float4 compressHi(float4 c, float t, float k) {
    float m = max3(c);
    if (k <= 0.0f || m <= t) return c;
    float u = m - t;
    // stable form of the quadratic root: no cancellation when k*u is small
    float d = 2.0f * u / (1.0f + SQRT(1.0f + 4.0f * k * u));
    float s = (t + d) / m;
    return F4(c.x * s, c.y * s, c.z * s, c.w);
}

// ---------------------------------------------------------------- sampling

FN float4 at(GLOBAL const float4* b, int off, int stride, int w, int h, int x, int y) {
    return b[off + clampi(y, 0, h - 1) * stride + clampi(x, 0, w - 1)];
}

// x, y in pixel units where pixel centres sit at .5
FN float4 bilinear(GLOBAL const float4* b, int off, int stride, int w, int h, float x, float y) {
    x = clampf(x, 0.5f, (float)w - 0.5f) - 0.5f;
    y = clampf(y, 0.5f, (float)h - 0.5f) - 0.5f;
    int ix = (int)x, iy = (int)y;
    float fx = x - (float)ix, fy = y - (float)iy;
    int ix1 = ix + 1 < w ? ix + 1 : ix;
    int r0 = off + iy * stride;
    int r1 = off + (iy + 1 < h ? iy + 1 : iy) * stride;
    return (b[r0 + ix] * (1.0f - fx) + b[r0 + ix1] * fx) * (1.0f - fy)
         + (b[r1 + ix] * (1.0f - fx) + b[r1 + ix1] * fx) * fy;
}

FN float crW(int i, float f) {   // Catmull-Rom
    if (i == 0) return f * (-0.5f + f * (1.0f - 0.5f * f));
    if (i == 1) return 1.0f + f * f * (-2.5f + 1.5f * f);
    if (i == 2) return f * (0.5f + f * (2.0f - 1.5f * f));
    return f * f * (-0.5f + 0.5f * f);
}
FN float bsW(int i, float f) {   // cubic B-spline, for smooth upsampling
    float g = 1.0f - f;
    if (i == 0) return g * g * g / 6.0f;
    if (i == 1) return (4.0f - 6.0f * f * f + 3.0f * f * f * f) / 6.0f;
    if (i == 2) return (4.0f - 6.0f * g * g + 3.0f * g * g * g) / 6.0f;
    return f * f * f / 6.0f;
}
// No ringing around bright points: kept between its two neighbours, first along the
// two nearest rows and then between them, so that nothing jumps where one pixel ends.
FN float4 between(float4 s, float4 a, float4 b) {
    return F4(clampf(s.x, FMIN(a.x, b.x), FMAX(a.x, b.x)), clampf(s.y, FMIN(a.y, b.y), FMAX(a.y, b.y)),
              clampf(s.z, FMIN(a.z, b.z), FMAX(a.z, b.z)), clampf(s.w, FMIN(a.w, b.w), FMAX(a.w, b.w)));
}
FN float4 cubic(GLOBAL const float4* b, int off, int stride, int w, int h, float x, float y, int spline) {
    float px = clampf(x, 0.0f, (float)w) - 0.5f, py = clampf(y, 0.0f, (float)h) - 0.5f;
    int ix = (int)FLOOR(px), iy = (int)FLOOR(py);
    float fx = px - (float)ix, fy = py - (float)iy;
    float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f), up = s, down = s;
    float wx[4], wy[4];
    int j;
    for (j = 0; j < 4; j++) {
        wx[j] = spline ? bsW(j, fx) : crW(j, fx);
        wy[j] = spline ? bsW(j, fy) : crW(j, fy);
    }
    int x0 = clampi(ix - 1, 0, w - 1), x1 = clampi(ix, 0, w - 1), x2 = clampi(ix + 1, 0, w - 1), x3 = clampi(ix + 2, 0, w - 1);
    for (j = 0; j < 4; j++) {
        int r = off + clampi(iy + j - 1, 0, h - 1) * stride;
        float4 row = b[r + x0] * wx[0] + b[r + x1] * wx[1] + b[r + x2] * wx[2] + b[r + x3] * wx[3];
        if (!spline && (j == 1 || j == 2)) {
            row = between(row, b[r + x1], b[r + x2]);
            if (j == 1) up = row;
            else down = row;
        }
        s = s + row * wy[j];
    }
    return spline ? s : between(s, up, down);
}

FN float4 sharp(GLOBAL const float4* b, int stride, int w, int h, float x, float y, int bicubic) {
    if (bicubic) return cubic(b, 0, stride, w, h, x, y, 0);
    return bilinear(b, 0, stride, w, h, x, y);
}

// Reads the full image (level 0) or one half-size step down per level.
FN float4 mipAt(GLOBAL const float4* full, GLOBAL const float4* mips, PARAMS P, int lod, float x, float y) {
    if (lod <= 0) return bilinear(full, 0, P->w, P->w, P->h, x, y);
    int l = lod - 1;
    while (l > 0 && P->mipW[l] <= 0) l--;        // small pictures have fewer steps
    float sx = (float)P->mipW[l] / (float)P->w, sy = (float)P->mipH[l] / (float)P->h;
    return bilinear(mips, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l], x * sx, y * sy);
}

FN int lodFor(float spacing, int maxLod) {
    if (spacing <= 1.0f) return 0;
    return clampi((int)(LOG2(spacing) + 0.5f), 0, maxLod);
}

// ---------------------------------------------------------------- kernels
// All have the same arguments: four inputs, one output, frame and pass values.

#define ARGS GLOBAL const float4* in0, GLOBAL const float4* in1, GLOBAL const float4* in2, \
             GLOBAL const float4* in3, GLOBAL float4* out, PARAMS P, PASS Q, int x, int y

FN float depthAdjust(PARAMS P, float z) {
    z = clampf(finite0(z), 0.0f, 1.0f);
    if (P->depthInvert) z = 1.0f - z;
    z = clampf((z - P->depthFar) / FMAX(P->depthNear - P->depthFar, 1e-3f), 0.0f, 1.0f);
    return P->depthGamma == 1.0f || z <= 0.0f ? z : POW(z, P->depthGamma);
}
FN float depthRaw(GLOBAL const float4* d, PARAMS P, float u, float v) {
    return depthAdjust(P, bilinear(d, 0, P->depthStride, P->depthW, P->depthH, u * (float)P->depthW, v * (float)P->depthH).x);
}

FN float4 guideAt(GLOBAL const float4* src, PARAMS P, PASS Q, float x, float y) {
    float4 c = at(src, 0, Q->srcStride, P->w, P->h, (int)FLOOR(x), (int)FLOOR(y));
    return F4(clampf(finite0(c.x), 0.0f, 1.2f), clampf(finite0(c.y), 0.0f, 1.2f), clampf(finite0(c.z), 0.0f, 1.2f), 0.0f);
}

// Depth maps are smaller and softer than the picture. Neighbours that look like
// this pixel count more, which pulls depth edges onto picture edges.
FN float depthClean(GLOBAL const float4* src, GLOBAL const float4* d, PARAMS P, PASS Q, float px, float py) {
    if (P->edgeClean <= 0.0f) return depthRaw(d, P, px / (float)P->w, py / (float)P->h);
    float4 g0 = guideAt(src, P, Q, px, py);
    float strict = 196.0f * P->edgeClean * P->edgeClean;
    float rx = FMAX((float)P->w / (float)P->depthW, 1.5f * P->renderScale);
    float ry = FMAX((float)P->h / (float)P->depthH, 1.5f * P->renderScale);
    float sum = 0.0f, ws = 0.0f;
    int i, j;
    for (j = -2; j <= 2; j++)
        for (i = -2; i <= 2; i++) {
            float qx = px + (float)i * rx, qy = py + (float)j * ry;
            float4 g = guideAt(src, P, Q, qx, qy);
            float dr = g.x - g0.x, dg = g.y - g0.y, db = g.z - g0.z;
            float w = EXP(-0.22f * (float)(i * i + j * j) - (0.3f * dr * dr + 0.5f * dg * dg + 0.2f * db * db) * strict);
            if (w < 0.004f) continue;
            sum += w * depthRaw(d, P, qx / (float)P->w, qy / (float)P->h);
            ws += w;
        }
    return sum / ws;                             // the pixel itself always counts
}

// Signed blur radius in pixels for a depth and a distance from the centre.
FN float cocFor(PARAMS P, float z, float zf, float r2) {
    float d = zf - z;      // disparity difference, which real defocus is linear in
    float s = d < 0.0f ? -1.0f : 1.0f;
    d = FMAX(FABS(d) - P->focusRange, 0.0f) * s;
    d = clampf(d * P->maxCoc, -P->maxCoc, P->maxCoc);
    float c = d + P->fieldCurve * r2;
    // A curved field blurs the subject, but does not put it in front. Nor does a
    // blur too small to see, which rounding alone could tip either way.
    return d > -0.25f ? FABS(c) : c;
}

FN void px_prep(ARGS) {
    float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
    float sx = fx, sy = fy;
    // removal undoes the lens that shot the footage, so it stays frame-centred
    float hx = 0.5f * (float)P->w, hy = 0.5f * (float)P->h;
    float dx = (fx - hx) * P->invR, dy = (fy - hy) * P->invR;
    float r2 = dx * dx + dy * dy;
    float4 c;
    if (P->rmK != 0.0f || P->rmCA != 0.0f) {
        float m = P->rmScale * (1.0f + P->rmK * r2 * P->rmScale * P->rmScale);
        sx = hx + dx * m / P->invR;
        sy = hy + dy * m / P->invR;
        c = sharp(in0, Q->srcStride, P->w, P->h, sx, sy, P->bicubic);
        if (P->rmCA != 0.0f) {
            float a = 1.0f + P->rmCA, b = 1.0f - P->rmCA;
            c.x = sharp(in0, Q->srcStride, P->w, P->h, hx + (sx - hx) * a, hy + (sy - hy) * a, P->bicubic).x;
            c.z = sharp(in0, Q->srcStride, P->w, P->h, hx + (sx - hx) * b, hy + (sy - hy) * b, P->bicubic).z;
        }
    } else {
        c = in0[y * Q->srcStride + x];
    }
    c = F4(finite0(c.x), finite0(c.y), finite0(c.z), 0.0f);
    c = decode(c, P->transfer);
    c = F4(clampf(c.x, -1.0f, 4096.0f), clampf(c.y, -1.0f, 4096.0f), clampf(c.z, -1.0f, 4096.0f), 0.0f);
    if (P->rmVig != 0.0f) c = c * (1.0f + P->rmVig * r2);
    c = expandHi(c, P->hiT, P->hiK);

    dx = (fx - P->cx) * P->invR;
    dy = (fy - P->cy) * P->invR;
    r2 = dx * dx + dy * dy;
    float coc = FABS(P->fieldCurve * r2);
    if (P->hasDepth) {
        float zf = P->focus;
        if (P->focusPick) zf = depthRaw(in1, P, P->focusX, P->focusY);
        float z = depthClean(in0, in1, P, Q, sx, sy);
        coc = cocFor(P, z, zf, r2);
        if (P->splitOn) {                    // half a close-up lens: its own focus on one side
            float side = (fx / (float)P->w - 0.5f) * P->spX + (fy / (float)P->h - 0.5f) * P->spY - P->spPos;
            coc = lerpf(coc, cocFor(P, z, P->spFocus, r2), smooth(-P->spSoft, P->spSoft, side));
        }
    }
    c.w = coc;
    out[y * P->w + x] = c;
}

// Halve an image: 4x4 tent in colour, nearest-to-camera blur radius in alpha.
// For the blur (Q->step 1), what is sharp hardly counts beside what is blurred: only
// blurred places look things up here, and a sharp subject must not colour them.
FN void px_down(ARGS) {
    float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float m = 1e9f;
    int i, j;
    // exact ratio, so odd sizes stay aligned with the full image
    float px = ((float)x + 0.5f) * (float)Q->inW / (float)Q->w - 0.5f;
    float py = ((float)y + 0.5f) * (float)Q->inH / (float)Q->h - 0.5f;
    int ix = (int)FLOOR(px), iy = (int)FLOOR(py);
    float ws = 0.0f, most = 0.0f;
    if (Q->step)
        for (j = -1; j <= 2; j++)
            for (i = -1; i <= 2; i++)
                most = FMAX(most, FABS(at(in0, Q->inOff, Q->inStride, Q->inW, Q->inH, ix + i, iy + j).w));
    for (j = -1; j <= 2; j++)
        for (i = -1; i <= 2; i++) {
            float w = FMAX(2.0f - FABS((float)(ix + i) - px), 0.0f) * FMAX(2.0f - FABS((float)(iy + j) - py), 0.0f);
            float4 c = at(in0, Q->inOff, Q->inStride, Q->inW, Q->inH, ix + i, iy + j);
            // lamps keep all their light, for the flares
            if (Q->step) {
                float k = (FABS(c.w) + 1.0f) / (most + 1.0f);
                w *= clampf(FMAX(k * k, max3(c) - 1.0f), 0.0f, 1.0f);
            }
            s = s + c * w;
            ws += w;
            m = FMIN(m, c.w);
        }
    s = s * (1.0f / ws);
    if (Q->b <= 0.0f && (!Q->step || m < 0.0f)) s.w = m;
    out[Q->outOff + y * Q->outStride + x] = s;
}

// The largest foreground blur that could reach this place.
FN float nearReach(GLOBAL const float4* mips, PARAMS P, float fx, float fy) {
    int nl = 0, i, j;
    float lim = FMAX(P->maxCoc, FABS(P->fieldCurve)) * FMAX(P->sqx, P->sqy) * 1.4f, r = 0.0f;
    while (nl < MAX_MIPS - 1 && P->mipW[nl + 1] > 0 && (float)(2 << nl) < lim) nl++;
    int nx = clampi((int)(fx * (float)P->mipW[nl] / (float)P->w), 0, P->mipW[nl] - 1);
    int ny = clampi((int)(fy * (float)P->mipH[nl] / (float)P->h), 0, P->mipH[nl] - 1);
    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++)
            r = FMAX(r, -at(mips, P->mipOff[nl], P->mipW[nl], P->mipW[nl], P->mipH[nl], nx + i, ny + j).w);
    return r;
}

// What the blur looks up all the time lies close together in one table of its own:
// the samples along a golden spiral (direction times the root of the number, that
// root, the edge of the aperture there), then the blur radius of every pixel, then
// how bright it gets in each place, laid out as the smaller versions of the picture.
// Pixels behind an outline have some of the subject in them, so they pass for sharp
// and keep out of the blur.
FN void px_coc(ARGS) {
    float c = in0[y * P->w + x].w, m = c;
    int d = (int)FMAX(1.5f * P->renderScale, 1.0f), i, j;
    if (c > 2.0f) {
        for (j = -d; j <= d; j += d)
            for (i = -d; i <= d; i += d)
                m = FMIN(m, in0[clampi(y + j, 0, P->h - 1) * P->w + clampi(x + i, 0, P->w - 1)].w);
        if (m < 0.6f * c - 1.0f) c = 0.0f;
    }
    ((GLOBAL float*)out)[4 * SPIRAL + y * P->w + x] = c;
}
FN void px_peak(ARGS) {
    GLOBAL float* to = (GLOBAL float*)out + 4 * SPIRAL + P->w * P->h;
    int l = Q->step, i, j;
    float m = 0.0f;
    if (l == 0) m = max3(in0[y * P->mipW[0] + x]);
    else {
        GLOBAL const float* from = (GLOBAL const float*)in1 + 4 * SPIRAL + P->w * P->h + P->mipOff[l - 1];
        int w = P->mipW[l - 1], h = P->mipH[l - 1];
        for (j = 0; j < 2; j++)
            for (i = 0; i < 2; i++) m = FMAX(m, from[clampi(2 * y + j, 0, h - 1) * w + clampi(2 * x + i, 0, w - 1)]);
    }
    to[P->mipOff[l] + y * P->mipW[l] + x] = m;
}

// Is there a light within reach that stands out from what is around it?
FN int lights(GLOBAL const float4* mips, GLOBAL const float* look, PARAMS P, float fx, float fy, float reach) {
    GLOBAL const float* peak = look + 4 * SPIRAL + P->w * P->h;
    int l = 0, i, j;
    while (l < MAX_MIPS - 1 && P->mipW[l + 1] > 0 && (float)(2 << l) < reach) l++;
    int w = P->mipW[l], h = P->mipH[l];
    int nx = clampi((int)(fx * (float)w / (float)P->w), 0, w - 1), ny = clampi((int)(fy * (float)h / (float)P->h), 0, h - 1);
    float most = 0.0f, mean = 0.0f;
    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++) {
            int k = P->mipOff[l] + clampi(ny + j, 0, h - 1) * w + clampi(nx + i, 0, w - 1);
            most = FMAX(most, peak[k]);
            mean += max3(mips[k]);
        }
    return most * 9.0f > 1.5f * mean;
}

// Lens blur. Gathers over the aperture shape, with foreground and background
// kept apart so sharp subjects do not smear into what is behind them. c0 is the
// pixel itself with its blur radius, R how far to look.
FN float4 gather(GLOBAL const float4* in0, GLOBAL const float4* in1, GLOBAL const float* look, PARAMS P, float fx, float fy, float4 c0, float R) {
    float cocP = c0.w;
    if (R < 0.5f) return c0;

    // aperture to image: swirl along the radius of the picture as the lens throws it,
    // then the squeeze, which keeps ovals upright everywhere
    float px = (fx - P->cx) * P->invR, py = (fy - P->cy) * P->invR;
    float dx = px * P->sqx, dy = py * P->sqy;
    float r = SQRT(dx * dx + dy * dy);
    float ux = r > 1e-5f ? dx / r : 1.0f, uy = r > 1e-5f ? dy / r : 0.0f;
    float sw = P->swirl * r * r;
    float a = 1.0f / FMAX(1.0f + sw, 0.3f), b = FMAX(1.0f + 0.35f * sw, 0.5f), wide = 1.0f + P->grow * r * r;
    // Across and along that radius the light focuses at different depths, which adds
    // a length that does not depend on how blurred the background is. This is what
    // makes a Petzval swirl, also behind a subject that stands close to it.
    if (cocP > 0.0f && (P->turn != 0.0f || P->lean != 0.0f)) {
        float k = r * r / R;
        a = clampf(a + P->lean * k, 0.2f, 3.0f);
        b = clampf(b + P->turn * k, 0.3f, 4.0f);
    }
    float thin = FMIN(1.0f, P->clipFrom / FMAX(SQRT(px * px + py * py), 1e-5f));
    float catx = px * P->catX * thin, caty = py * P->catY * thin, cutx = px * P->cutX * thin, cuty = py * P->cutY * thin;
    // The edges of the discs shine more towards the corners, more on one side than on
    // the other, and more in a small blur: the faults behind that do not grow with it.
    float rimc = P->rimc * r + P->bubble / FMAX(R, 1.0f), arc = P->arc * SQRT(r);
    int rims = rimc != 0.0f || arc != 0.0f;
    float midx = 0.5f * (cutx - catx * P->sqy / P->sqx), midy = 0.5f * (cuty - caty);
    float narrow = P->sqx / P->sqy, most = FMAX(wide, 1.0f);
    a *= wide;
    b *= wide;
    float m00 = a * ux * ux + b * uy * uy, m01 = (a - b) * ux * uy, m11 = a * uy * uy + b * ux * ux;
    int cats = P->catX > 0.0f && SQRT(catx * catx + caty * caty) + most > P->catR;
    int cuts = P->cutX > 0.0f && SQRT(cutx * cutx + cuty * cuty) + most > P->cutR;

    // small discs need fewer samples
    float size = R * FMAX(a, b);
    int few = size < 4.0f || (size < 10.0f && R * R * a * b < 10.0f), draft = P->taps < MAX_TAPS, i;
    int n = (few ? FEW_TAPS : P->taps) / (few == draft && R < 10.0f ? 2 : 1);
    // The discs of lights show what the lens does, so they get more, but no closer
    // than the pixels are.
    int turns = clampi((int)(2.5f * R * R / (float)n) + 1, 1, P->turns);
    if (turns > 1 && !lights(in1, look, P, fx, fy, FMAX(size, R) * FMAX(P->sqx, P->sqy))) turns = 1;
    n *= turns;
    float scale = 1.0f / SQRT((float)n), spacing = R * 1.7725f * scale;
    // no narrower than two pixels, or a light of a single pixel leaves speckles in its disc
    float reach = spacing * SQRT(FMAX(a * b, 1.0f)) * 1.1f;
    int lod = lodFor(P->turns > 1 ? FMAX(reach, FMIN(2.0f, 0.5f * R)) : reach, 5);
    float aa = FMAX(spacing, 1.0f);

    float4 nearC = F4(0.0f, 0.0f, 0.0f, 0.0f), farC = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float4 nearW = nearC, farW = nearC;        // per colour, so that even areas stay neutral
    GLOBAL const float* cocs = look + 4 * SPIRAL;
    for (i = 0; i < n; i++) {
        float qx = look[4 * i] * scale, qy = look[4 * i + 1] * scale, qr = look[4 * i + 2] * scale, edge = look[4 * i + 3];
        float vx = m00 * qx + m01 * qy, vy = m01 * qx + m11 * qy;
        float ox = -vx * P->sqx * R, oy = -vy * P->sqy * R;
        int ix = clampi((int)FLOOR(fx + ox), 0, P->w - 1), iy = clampi((int)FLOOR(fy + oy), 0, P->h - 1);
        float cs = cocs[iy * P->w + ix];
        int isNear = cs < 0.0f;
        float rad = isNear ? -cs : FMIN(cs, FMAX(cocP, 0.0f));
        if (!isNear && cocP < 0.0f) rad = cs;             // behind a blurred foreground
        float d = qr * R;                                  // distance in aperture pixels
        float inside = clampf((rad * edge - d) / aa + 0.5f, 0.0f, 1.0f);
        if (inside <= 0.0f) continue;
        float ir = 1.0f / FMAX(rad, 0.5f);
        float qn = d * ir;                                 // 0 centre .. 1 rim
        // cat's eye: the barrel clips the disc towards the frame edge
        // from the outside with its front, from the inside with its back, and the
        // other way round in front of the focus
        float room = 1.0f - qn / edge, side = (isNear ? -R : R) * ir * wide;      // to the nearest edge of the disc
        vx = qx * side;
        vy = qy * side;
        if (cats || cuts) {
            if (cats) {
                float gx = vx * narrow + catx, gy = vy + caty;
                float gap = P->catR - SQRT(gx * gx + gy * gy);
                inside *= clampf(gap * rad / aa + 0.5f, 0.0f, 1.0f);
                room = FMIN(room, gap);
            }
            if (cuts) {
                float gx = vx - cutx, gy = vy - cuty;
                float gap = P->cutR - SQRT(gx * gx + gy * gy);
                inside *= clampf(gap * rad / aa + 0.5f, 0.0f, 1.0f);
                room = FMIN(room, gap);
            }
            if (inside <= 0.0f) continue;
        }
        float q2 = FMIN(qn * qn / (edge * edge), 1.0f);
        // light across the disc, from its table of rings
        float at16 = clampf(q2 * (float)DISC_RINGS - 0.5f, 0.0f, (float)DISC_RINGS - 1.001f);
        int ring = (int)at16;
        float part = at16 - (float)ring;
        float dr = lerpf(P->disc[isNear][ring][0], P->disc[isNear][ring + 1][0], part);
        float dg = lerpf(P->disc[isNear][ring][1], P->disc[isNear][ring + 1][1], part);
        float db = lerpf(P->disc[isNear][ring][2], P->disc[isNear][ring + 1][2], part);
        float even = inside;
        if (rims) {
            float gx = vx - midx, gy = vy - midy, rim = rimc;
            if (arc != 0.0f) rim += arc * (gx * ux + gy * uy) / FMAX(SQRT(gx * gx + gy * gy), 0.01f);
            rim = clampf(rim, -0.25f, 1.25f);
            float e2 = 1.0f - clampf(room, 0.0f, 1.0f), e4;
            e2 *= e2;
            e4 = e2 * e2;
            even *= FMAX(1.0f + (isNear ? -rim : rim) * (4.0f * e4 * e4 - 0.8f), 0.1f);
        }
        if (P->onion > 0.0f) even *= 1.0f + P->onion * 0.5f * COS(qn * 31.4159f);
        dr = FMAX(dr, 0.02f) * even;
        dg = FMAX(dg, 0.02f) * even;
        db = FMAX(db, 0.02f) * even;
        float4 c = mipAt(in0, in1, P, lod, fx + ox, fy + oy);
        if (isNear) {
            float w = R * R * ir * ir / (float)n;
            nearC = nearC + F4(c.x * dr, c.y * dg, c.z * db, 0.0f) * w;
            nearW = nearW + F4(dr, dg, db, 0.0f) * w;
        } else {
            // a sharp subject beside a blurred place stands in front of it, and is no part of it
            float w = ir * ir * (cocP > 0.0f ? clampf(4.0f * cs / cocP - 0.4f, 0.0f, 1.0f) : 1.0f);
            farC = farC + F4(c.x * dr, c.y * dg, c.z * db, 0.0f) * w;
            farW = farW + F4(dr, dg, db, 0.0f) * w;
        }
    }
    float4 o;
    float nearA = nearW.y;
    // the pixel itself, so nothing goes missing when few taps land
    float own = 1.0f / FMAX(FABS(cocP), 0.5f);
    own = own * own * (FABS(cocP) < 1.0f ? 1.0f : 0.02f);
    if (cocP >= 0.0f) {
        farC = farC + c0 * own;
        farW = farW + F4(own, own, own, 0.0f);
    } else {
        nearA = 1.0f;                            // what is in front hides what is behind
        nearC = nearC + c0 * own;
        nearW = nearW + F4(own, own, own, 0.0f);
    }
    if (nearA > 0.0f) nearC = F4(nearC.x / nearW.x, nearC.y / nearW.y, nearC.z / nearW.z, 0.0f);
    if (farW.y > 0.0f) farC = F4(farC.x / farW.x, farC.y / farW.y, farC.z / farW.z, 0.0f);
    if (nearA > 0.0f && farW.y <= 0.0f) o = nearC;
    else if (nearA > 0.0f) {
        float k = clampf(nearA, 0.0f, 1.0f);
        o = farC * (1.0f - k) + nearC * k;
    } else if (farW.y > 0.0f) o = farC;
    else o = c0;
    // ease in, so barely blurred areas stay crisp
    float e = clampf((R - 0.5f) / 1.0f, 0.0f, 1.0f);
    o = c0 * (1.0f - e) + o * e;
    o.w = cocP;
    return o;
}

// Every pixel (Q->step 0), or a half-size version whose alpha says how far the
// foreground reaches (Q->step 1).
FN void px_bokeh(ARGS) {
    float fx = ((float)x + 0.5f) * (float)P->w / (float)Q->w, fy = ((float)y + 0.5f) * (float)P->h / (float)Q->h;
    float4 c0 = in0[clampi((int)fy, 0, P->h - 1) * P->w + clampi((int)fx, 0, P->w - 1)];
    float nearR = nearReach(in1, P, fx, fy);
    float R = FMAX(FABS(c0.w), nearR);
    // px_merge never looks at the half-size version of a small blur
    float4 o = Q->step && R < P->mergeFrom * 0.7f ? c0 : gather(in0, in1, (GLOBAL const float*)in3, P, fx, fy, c0, R);
    if (Q->step) o.w = nearR;
    out[y * Q->w + x] = o;
}

// Large blurs come from the half-size version in in2, where nobody can see the
// difference. Small ones are worked out here in full detail.
FN void px_merge(ARGS) {
    float4 c0 = in0[y * P->w + x], s = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float fx = (float)x + 0.5f, fy = (float)y + 0.5f, ws = 0.0f, nearR = 0.0f;
    float kx = (float)P->w / (float)Q->inW, ky = (float)P->h / (float)Q->inH;
    float hx = fx / kx - 0.5f, hy = fy / ky - 0.5f;
    int ix = (int)FLOOR(hx), iy = (int)FLOOR(hy), i, j;
    float ax = hx - (float)ix, ay = hy - (float)iy, closest = 1e9f;
    for (j = 0; j < 2; j++)
        for (i = 0; i < 2; i++) {
            int qx = clampi(ix + i, 0, Q->inW - 1), qy = clampi(iy + j, 0, Q->inH - 1);
            float4 c = in2[qy * Q->inW + qx];
            // neighbours at another depth must not leak in
            float z = at(in0, 0, P->w, P->w, P->h, (int)(((float)qx + 0.5f) * kx), (int)(((float)qy + 0.5f) * ky)).w;
            float w = (i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay) + 1e-3f;
            float apart = FABS(z - c0.w) / (1.0f + FABS(c0.w));
            w = w / (0.02f + apart);
            closest = FMIN(closest, apart);
            s = s + c * w;
            ws += w;
            nearR = FMAX(nearR, c.w);
        }
    s = s * (1.0f / ws);
    float R = FMAX(FABS(c0.w), nearR), t = smooth(P->mergeFrom, P->mergeFrom * 1.75f, R);
    if (closest > 0.5f) t = 0.0f;                // the half-size version has nothing at this depth
    if (t < 1.0f) s = gather(in0, in1, (GLOBAL const float*)in3, P, fx, fy, c0, R) * (1.0f - t) + s * t;
    s.w = c0.w;
    out[y * P->w + x] = s;
}

// Any size to any other near it.
FN void px_scale(ARGS) {
    out[y * Q->outStride + x] = bilinear(in0, 0, Q->inStride, Q->inW, Q->inH, ((float)x + 0.5f) * (float)Q->inW / (float)Q->w,
                                         ((float)y + 0.5f) * (float)Q->inH / (float)Q->h);
}

// Soft corners, coma tails and astigmatism, growing away from the centre.
FN void px_aberr(ARGS) {
    float4 c0 = in0[y * P->w + x];
    float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
    float dx = (fx - P->cx) * P->invR, dy = (fy - P->cy) * P->invR;
    float r2 = dx * dx + dy * dy, r = SQRT(r2);
    float s = P->soft * r2 * r, cm = P->coma * r2;
    float R = FMAX(s, 0.0f) + FABS(cm);
    if (R < 0.35f) { out[y * P->w + x] = c0; return; }
    float ux = dx / FMAX(r, 1e-5f), uy = dy / FMAX(r, 1e-5f);
    float4 sum = F4(0.0f, 0.0f, 0.0f, 0.0f);
    float ws = 0.0f;
    int few = R < 4.0f;
    int i, thin = few && P->taps < MAX_TAPS ? 2 : 1;        // drafts
    int n = few ? FEW_TAPS / thin : (P->taps < 64 ? P->taps : 64);
    int lod = lodFor(R * 1.7725f / SQRT((float)n), 4);
    float skip = (float)P->taps / (float)n;
    for (i = 0; i < n; i++) {
        int k = clampi((int)(((float)i + 0.5f) * skip), 0, P->taps - 1);
        float qx = few ? P->few[i * thin][0] : P->tap[k][0], qy = few ? P->few[i * thin][1] : P->tap[k][1];
        float t = few ? (float)i / (float)n : (float)k / (float)P->taps;
        // coma: ever larger, fainter circles sliding outwards
        float rad = (s * (1.0f + P->astig * qx * qx) + FABS(cm) * 0.45f * t);
        float ox = ux * (qx * rad - cm * t) - uy * qy * rad;
        float oy = uy * (qx * rad - cm * t) + ux * qy * rad;
        float w = EXP(-1.6f * t) * (1.0f - 0.55f * t);
        sum = sum + mipAt(in0, in1, P, lod, fx + ox, fy + oy) * w;
        ws += w;
    }
    sum = sum * (1.0f / ws);
    float e = clampf((R - 0.35f) / 0.9f, 0.0f, 1.0f);
    sum = c0 * (1.0f - e) + sum * e;
    sum.w = c0.w;
    out[y * P->w + x] = sum;
}

// Glow pyramid: this level's share plus everything wider, smoothly upsampled.
FN void px_up(ARGS) {
    int l = Q->step;
    float4 c = in0[P->mipOff[l] + y * P->mipW[l] + x];
    c = F4(c.x * P->glowW[l][0], c.y * P->glowW[l][1], c.z * P->glowW[l][2], 0.0f);
    if (l + 1 < MAX_MIPS && P->mipW[l + 1] > 0) {
        float u = ((float)x + 0.5f) * (float)P->mipW[l + 1] / (float)P->mipW[l];
        float v = ((float)y + 0.5f) * (float)P->mipH[l + 1] / (float)P->mipH[l];
        c = c + cubic(in1, P->mipOff[l + 1], P->mipW[l + 1], P->mipW[l + 1], P->mipH[l + 1], u, v, 1);
    }
    c.w = 0.0f;
    out[P->mipOff[l] + y * P->mipW[l] + x] = c;
}

// Where in the undistorted picture does an output pixel come from? Pixels in xy.
FN float4 warp(PARAMS P, float fx, float fy) {
    float px = (fx - P->cx) * P->invR * P->scale, py = (fy - P->cy) * P->invR * P->scale;
    float q2 = px * px + py * py;
    float m = 1.0f + P->k1 * q2 + P->k2 * q2 * q2;
    float mx = m + P->ax * py * py;              // vertical bow of anamorphics
    return F4(P->cx + px * mx / P->invR, P->cy + py * m / P->invR, 0.0f, 0.0f);
}

// How much a brightness counts as a light, 0 to 1. Judged the way the eye sees it,
// so that lights in a graded picture count too, although nothing in it is above white.
FN float lightness(PARAMS P, float m, float from) {
    if (P->transfer >= 1 && P->transfer <= 3) {
        float u = m;
        if (P->hiK > 0.0f && m > P->hiT) {
            float d = m - P->hiT;
            u = P->hiT + 2.0f * d / (1.0f + SQRT(1.0f + 4.0f * P->hiK * d));
        }
        return clampf((POW(u, 0.4545f) - from) / (1.0f - from), 0.0f, 1.0f);
    }
    return clampf(0.5f * LOG2(m / from), 0.0f, 1.0f);
}

// Is this place inside a lamp? Something much brighter than all that is around it, and
// about as wide as it is tall. The strokes of letters go on in some direction, and
// windows, walls and the sky go on in all of them. Looks at rings of growing size: all
// of the inner one has to be as bright, and nearly nothing of the outer one.
FN float inLamp(PARAMS P, GLOBAL const float4* pic, float px, float py, float m) {
    float best = 0.0f, r = 3.6f * P->renderScale;
    int s, i, j;
    // from the middle of what is bright right here, or small lamps come and go as they move
    float hx = (float)P->mipW[0] / (float)P->w, hy = (float)P->mipH[0] / (float)P->h;
    float step = FMAX(1.8f * P->renderScale, 1.0f), wx = 0.0f, wy = 0.0f, ws = 1e-6f;
    for (j = -3; j <= 3; j++)
        for (i = -3; i <= 3; i++) {
            float4 c = bilinear(pic, P->mipOff[0], P->mipW[0], P->mipW[0], P->mipH[0], (px + (float)i * step) * hx, (py + (float)j * step) * hy);
            float w = smooth(0.4f, 0.7f, max3(c) / m);
            wx += w * (float)i; wy += w * (float)j; ws += w;
        }
    px += wx / ws * step; py += wy / ws * step;
    for (s = 0; s < 28; s++, r *= 1.155f) {
        int l = clampi((int)(LOG2(FMAX(r * 0.2f, 1.0f)) + 0.5f), 0, MAX_MIPS - 1);
        while (l > 0 && P->mipW[l] <= 0) l--;
        float kx = (float)P->mipW[l] / (float)P->w, ky = (float)P->mipH[l] / (float)P->h;
        float in = 0.0f, over = 0.0f, haze = 0.0f;
        for (i = 0; i < 8; i++) {
            float a = 0.7853982f * (float)i;
            float4 c = bilinear(pic, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l], (px + COS(a) * r) * kx, (py + SIN(a) * r) * ky);
            in += 0.125f * smooth(0.4f, 0.7f, max3(c) / m);
        }
        in = smooth(0.6f, 0.95f, in);
        if (in <= 0.0f) break;
        if (in <= best) continue;
        for (i = 0; i < 16; i++) {
            float a = 0.3926991f * ((float)i + 0.5f), qx = px + COS(a) * r * 2.3f, qy = py + SIN(a) * r * 2.3f;
            if (qx < 0.0f || qy < 0.0f || qx >= (float)P->w || qy >= (float)P->h) continue;
            float4 c = bilinear(pic, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l], qx * kx, qy * ky);
            over += 0.0625f * smooth(0.3f, 0.65f, max3(c) / m);
            haze += 0.0625f * smooth(0.025f, 0.06f, max3(c) / m);
        }
        in *= 1.0f - smooth(0.06f, 0.2f, over);
        // something this large is a lamp when it is as bright as can be and glows on all sides,
        // and a screen, a shirt or a sheet of paper when not
        in *= lerpf(1.0f, smooth(0.7f, 0.95f, haze) * smooth(0.3f, 0.8f, lightness(P, m, 0.95f)), smooth(55.0f, 75.0f, r / P->renderScale));
        if (in <= best) continue;
        // letters come in lines: a dot or a bend of one has the others next to it, a lamp mostly has not
        over = 0.0f;
        for (i = 0; i < 60; i++) {
            float a = 0.3141593f * ((float)i + 0.33f * (float)(i / 20)), far = r * (i < 20 ? 3.4f : i < 40 ? 5.0f : 7.5f);
            float qx = px + COS(a) * far, qy = py + SIN(a) * far;
            if (qx < 0.0f || qy < 0.0f || qx >= (float)P->w || qy >= (float)P->h) continue;
            float4 c = bilinear(pic, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l], qx * kx, qy * ky);
            over += 0.0166667f * smooth(0.3f, 0.65f, max3(c) / m);
        }
        best = FMAX(best, in * (1.0f - smooth(0.05f, 0.12f, over)));
    }
    return best;
}

// Lights only: brighter than a counts in full up to b, and from r a little, the
// sooner the larger g, as if they were bl bright; large bright areas count less when Q->step is set. Read through the distortion, so that flares stay attached to the lamps in the
// finished picture.
FN void px_bright(ARGS) {
    // judged at half size, before averaging down hides small lamps
    float sx = (float)P->w / (float)P->mipW[0], sy = (float)P->h / (float)P->mipH[0];
    float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
    int i, j;
    for (j = 0; j < 2; j++)
        for (i = 0; i < 2; i++) {
            float4 p = warp(P, ((float)(2 * x + i) + 0.5f) * sx, ((float)(2 * y + j) + 0.5f) * sy);
            float4 c = bilinear(in0, P->mipOff[0], P->mipW[0], P->mipW[0], P->mipH[0], p.x / sx, p.y / sy);
            float m = FMAX(max3(c), 1e-6f);
            float k = FMAX(m - Q->a, 0.0f);
            k = k * k / (k + 0.5f * Q->a + 1e-6f) / m;
            float t = FMIN(lightness(P, m, Q->r) * Q->g, 1.0f);
            int l = Q->inW;
            float4 r = bilinear(in0, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l],
                                p.x * (float)P->mipW[l] / (float)P->w, p.y * (float)P->mipH[l] / (float)P->h);
            if (Q->inH > 0) {
                float next = 0.001f * (float)Q->inH;
                l++;
                r = r * (1.0f - next) + bilinear(in0, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l],
                                                 p.x * (float)P->mipW[l] / (float)P->w, p.y * (float)P->mipH[l] / (float)P->h) * next;
            }
            // a bright sky or wall is no lamp: compare with what is around it
            // Something white has to stand out more than the dull lights of flat footage
            // do, or a cup or a shirt in daylight would throw streaks as well.
            float wall = Q->dy >= 1.0f ? Q->dx - 0.19f * smooth(P->hiT, 2.0f * P->hiT, m) : Q->dx;
            float room = 1.0f - Q->dy * smooth(0.3125f * wall, wall, max3(r) / m);
            t *= room;
            if (Q->dy >= 1.0f) k *= room;
            k = FMAX(k, Q->bl * t * t / m);
            k = FMIN(k, Q->b / m);           // one hot pixel must not fill the frame
            s = s + F4(FMAX(c.x, 0.0f), FMAX(c.y, 0.0f), FMAX(c.z, 0.0f), 0.0f) * (0.25f * k);
        }
    if (Q->step && luma(s) > 0.0f) {
        // w: how much of it is surely a lamp. px_crowd decides with that.
        float4 p = warp(P, ((float)x + 0.5f) * 2.0f * sx, ((float)y + 0.5f) * 2.0f * sy);
        float4 c = bilinear(in0, P->mipOff[0], P->mipW[0], P->mipW[0], P->mipH[0], p.x / sx, p.y / sy);
        float m = max3(c), sure = m > 1e-4f ? inLamp(P, in0, p.x, p.y, m) : 0.0f;
        // footage that keeps lights far above white needs no shape to tell them
        if (P->transfer < 1 || P->transfer > 3) sure = FMAX(sure, smooth(12.0f, 30.0f, m));
        s.w = luma(s) * sure;
    }
    out[P->flOff[0] + y * P->flW[0] + x] = s;
}

// How far into the dark side of a graduated filter a place in the picture is, 0 to 1.
FN float gradAt(PARAMS P, float u, float v) {
    return smooth(-P->grSoft, P->grSoft, (u - 0.5f) * P->grX + (v - 0.5f) * P->grY - P->grPos);
}

// The lamps, each by its share of all the light there is. A few keep nearly all of
// their flare. In a crowd of small ones no single lamp is strong enough to show one,
// and the flare of all of them together stays about that of one.
// With Q->step -2 it only sends the light through a graduated filter.
FN void px_crowd(ARGS) {
    int l = Q->step, top = Q->inW, i, j;
    float gs = 0.0f;
    if (l != -1) gs = gradAt(P, ((float)x + 0.5f) / (float)Q->w, ((float)y + 0.5f) / (float)Q->h);
    if (l == -2) {
        float4 c = in0[y * Q->w + x];
        out[y * Q->w + x] = F4(c.x * lerpf(1.0f, Q->r, gs), c.y * lerpf(1.0f, Q->g, gs), c.z * lerpf(1.0f, Q->bl, gs), 0.0f);
        return;
    }
    if (l < 0) {
        // first, once for the whole picture: all the light there is
        float4 all = F4(0.0f, 0.0f, 0.0f, 0.0f);
        for (j = 0; j < P->flH[top]; j++)
            for (i = 0; i < P->flW[top]; i++) all = all + in0[P->flOff[top] + j * P->flW[top] + i];
        out[0] = all;
        return;
    }
    float total = in1[0].w * (float)(P->flW[l] * P->flH[l]) / (float)(P->flW[top] * P->flH[top]);
    float4 here = bilinear(in0, P->flOff[l], P->flW[l], P->flW[l], P->flH[l], ((float)x + 0.5f) * (float)P->flW[l] / (float)Q->w,
                           ((float)y + 0.5f) * (float)P->flH[l] / (float)Q->h);
    float share = 12.0f * clampf(2.0f * here.w / FMAX(total, 1e-9f), 0.0f, 1.0f);
    float part = share / (1.0f + share);
    // Of all that is bright here, how much is lamp? Next to letters the dot of an i
    // looks like one, but most of what is around it does not.
    float lamps = 1.0f;
    for (i = 0; i < 2; i++) {
        int n = l - i * 2 < 0 ? 0 : l - i * 2;
        float4 c = bilinear(in0, P->flOff[n], P->flW[n], P->flW[n], P->flH[n], ((float)x + 0.5f) * (float)P->flW[n] / (float)Q->w,
                            ((float)y + 0.5f) * (float)P->flH[n] / (float)Q->h);
        lamps *= smooth(0.03f, 0.12f, c.w / FMAX(luma(c), 1e-9f));
    }
    part *= lamps;
    // the lens sees them through the filters
    float4 lamp = in0[y * Q->w + x] * (FMIN(1.2f * part * SQRT(part), 1.0f) * Q->a);
    out[y * Q->w + x] = F4(lamp.x * lerpf(1.0f, P->grR, gs), lamp.y * lerpf(1.0f, P->grG, gs), lamp.z * lerpf(1.0f, P->grB, gs), lamp.w);
}

// What is bright around a place: cells of Q->a pixels from Q->dx, Q->dy on, where things
// are in the finished picture. The brightest in each, the average, how much of a light that
// is, and how warm. With Q->step from the host's own picture, without preparing all of it.
FN void px_seek(ARGS) {
    int l = Q->inW, i, j;
    float kx = (float)P->mipW[l] / (float)P->w, ky = (float)P->mipH[l] / (float)P->h, most = 0.0f, all = 0.0f, warm = 0.0f;
    for (j = 0; j < 4; j++)
        for (i = 0; i < 4; i++) {
            float px = Q->dx + ((float)x + ((float)i + 0.5f) * 0.25f) * Q->a, py = Q->dy + ((float)y + ((float)j + 0.5f) * 0.25f) * Q->a;
            if (px < 0.0f || py < 0.0f || px >= (float)P->w || py >= (float)P->h) continue;
            float4 p = warp(P, px, py);
            float4 c;
            float m;
            if (Q->step) {
                float hx = 0.5f * (float)P->w, hy = 0.5f * (float)P->h, ex = (p.x - hx) * P->invR, ey = (p.y - hy) * P->invR;
                float n = P->rmScale * (1.0f + P->rmK * (ex * ex + ey * ey) * P->rmScale * P->rmScale);
                int ix = (int)FLOOR(hx + ex * n / P->invR), iy = (int)FLOOR(hy + ey * n / P->invR);
                if (ix < 0 || iy < 0 || ix >= P->w || iy >= P->h) continue;
                c = in0[iy * Q->srcStride + ix];
                c = expandHi(decode(F4(finite0(c.x), finite0(c.y), finite0(c.z), 0.0f), P->transfer), P->hiT, P->hiK);
            } else c = bilinear(in0, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l], p.x * kx, p.y * ky);
            m = FMIN(max3(c), 4096.0f);
            if (!(m > 0.0f)) continue;
            if (m > most) { most = m; warm = (c.x - c.z) / m; }
            all += m * 0.0625f;
        }
    out[Q->outOff + y * Q->outStride + x] = F4(most, all, most > 0.0f ? lightness(P, most, Q->r) : 0.0f, warm);
}

// Lights the user placed. Adds them to what is there when Q->step is set. w is what
// feeds the lines, as in the first pass of px_streak, and the colour the reflections.
FN void px_place(ARGS) {
    float sx = (float)P->w / (float)P->mipW[0], sy = (float)P->h / (float)P->mipH[0];
    float kx = (float)P->w / (float)P->flW[0], ky = (float)P->h / (float)P->flH[0];
    float4 o = Q->step ? in1[y * Q->w + x] : F4(0.0f, 0.0f, 0.0f, 0.0f);
    int n, i, j;
    if (Q->step > 1) o.w = luma(o);             // lines without a known thickness take all of a lamp
    for (n = 0; n < P->lightCount; n++) {
        float r = FABS(P->light[n][2]), dx = ((float)x + 0.5f) * kx - P->light[n][0], dy = ((float)y + 0.5f) * ky - P->light[n][1];
        float soft = FMAX(kx, 0.1f * r), in = clampf((r - SQRT(dx * dx + dy * dy)) / soft + 0.5f, 0.0f, 1.0f);
        // one smaller than a pixel here is as much weaker
        if (r < kx) in *= r * r / (kx * kx);
        float4 s = F4(1.0f, 1.0f, 1.0f, 0.0f) * Q->b;
        if (in <= 0.0f) continue;
        if (P->light[n][2] > 0.0f) {
            s = F4(0.0f, 0.0f, 0.0f, 0.0f);
            for (j = 0; j < 2; j++)
                for (i = 0; i < 2; i++) {
                    float4 p = warp(P, ((float)(2 * x + i) + 0.5f) * sx, ((float)(2 * y + j) + 0.5f) * sy);
                    float4 c = bilinear(in0, P->mipOff[0], P->mipW[0], P->mipW[0], P->mipH[0], p.x / sx, p.y / sy);
                    float m = FMAX(max3(c), 1e-6f);
                    // a dull one still counts for half: the user says that it is a light
                    float k = smooth(0.0f, 0.4f, lightness(P, m, Q->r)) * clampf(m, 0.5f * Q->b, Q->b) / m;
                    s = s + F4(FMAX(c.x, 0.0f), FMAX(c.y, 0.0f), FMAX(c.z, 0.0f), 0.0f) * (0.25f * k);
                }
        }
        s = F4(s.x * P->light[n][3], s.y * P->light[n][4], s.z * P->light[n][5], 0.0f) * (in * Q->a);
        float l = luma(s) * P->light[n][6] * Q->g;
        s = s * P->light[n][7];
        s.w = l;
        o = o + s;
    }
    out[y * Q->w + x] = o;
}

// Lines through lamps, for anamorphic streaks and star filters. A few sparse
// passes, largest step first. Feeding the source back in keeps a hot core with
// long faint tails.
FN void px_streak(ARGS) {
    int w = P->flW[0], h = P->flH[0], i;
    float4 c = F4(0.0f, 0.0f, 0.0f, 0.0f);
    if (Q->r > 0.0f) {                          // first, for a line of known thickness: the core of the lamps, softer
        int l = (int)(Q->r - 1.0f);
        float k = Q->r - 1.0f - (float)l, u = ((float)x + 0.5f) / (float)w, v = ((float)y + 0.5f) / (float)h;
        c = bilinear(in0, P->flOff[l], P->flW[l], P->flW[l], P->flH[l], u * (float)P->flW[l], v * (float)P->flH[l]) * (1.0f - k);
        if (P->flW[l + 1] > 0) l++;             // a frame of a few pixels has one level only
        c = c + bilinear(in0, P->flOff[l], P->flW[l], P->flW[l], P->flH[l], u * (float)P->flW[l], v * (float)P->flH[l]) * k;
        c = c * (c.w / FMAX(luma(c), 1e-9f));
        c.w = 0.0f;
        out[y * w + x] = c;
        return;
    }
    for (i = -3; i <= 3; i++) {
        float px = (float)x + 0.5f + (float)(i * Q->step) * Q->dx, py = (float)y + 0.5f + (float)(i * Q->step) * Q->dy;
        if (px < 0.0f || py < 0.0f || px >= (float)w || py >= (float)h) continue;      // light outside the frame is unknown
        float k = i == 0 ? 0.25f : (FABS((float)i) < 1.5f ? 0.1875f : (FABS((float)i) < 2.5f ? 0.125f : 0.0625f));
        c = c + bilinear(in0, 0, w, w, h, px, py) * k;
    }
    c = c * Q->a + in1[P->flOff[0] + y * w + x] * Q->b;
    // on the last pass of a filter: wide lines keep their place, thin ones show too
    if (Q->g > 0.0f) c = c * (1.0f / (1.0f + luma(c) * Q->g));
    out[y * w + x] = c;
}

// Colour one finished line and add it to the others.
FN void px_tint(ARGS) {
    int i = y * P->flW[0] + x;
    float4 s = in0[i];
    float l = luma(s);
    // lines take the coating colour, not the lamp colour, and that depends on where the lamp is
    float ax = ((float)x + 0.5f) / (float)P->flW[0] * (float)P->w - P->cx, ay = ((float)y + 0.5f) / (float)P->flH[0] * (float)P->h - P->cy;
    float a = FMIN((ax * ax + ay * ay) * P->invR * P->invR, 1.0f);
    float4 o = F4(lerpf(l, s.x, 0.4f) * lerpf(Q->r, Q->b, a), lerpf(l, s.y, 0.4f) * lerpf(Q->g, Q->dx, a),
                  lerpf(l, s.z, 0.4f) * lerpf(Q->bl, Q->dy, a), 0.0f) * Q->a;
    if (Q->step) o = o + in1[i];
    out[i] = o;
}

FN void px_ghost(ARGS) {
    int w = P->flW[0], h = P->flH[0], g, i;
    if (Q->step >= 2) {                         // done at half this size: join it with the lines
        float4 c = cubic(in0, 0, Q->inW, Q->inW, Q->inH, ((float)x + 0.5f) * (float)Q->inW / (float)w,
                         ((float)y + 0.5f) * (float)Q->inH / (float)h, 1);
        out[y * w + x] = Q->step == 2 ? in1[y * w + x] + c : c;
        return;
    }
    float fx = ((float)x + 0.5f) * (float)w / (float)Q->w, fy = ((float)y + 0.5f) * (float)h / (float)Q->h;
    float s4 = (float)w / (float)P->w;
    float cx = P->cx * s4, cy = P->cy * s4, longest = P->renderScale * 1920.0f * s4;
    float4 o = F4(0.0f, 0.0f, 0.0f, 0.0f);
    if (Q->step) o = in1[y * w + x];            // lines drawn so far
    float dx = fx - cx, dy = fy - cy;
    for (g = 0; g < P->ghostCount; g++) {
        float k = P->ghost[g][0], rad = P->ghost[g][1] * longest;
        // seen on one real lens: placed and shaped on its own across and upright
        int seen = P->ghost[g][10] > 0.0f;
        float ky = seen ? P->ghost[g][9] : k, rx = seen ? rad : rad * P->sqx, ry = seen ? P->ghost[g][10] * longest : rad * P->sqy;
        float hollow = P->ghost[g][11];
        if (seen) rad = SQRT(rx * ry);
        float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
        int n = clampi((int)(rad * rad) + 12, 12, P->ghostTaps);              // a small one needs fewer samples
        if (seen) n = clampi((int)(FMAX(rx, ry) * 3.0f) + 12, 12, P->taps < 2 * P->ghostTaps ? P->taps : 2 * P->ghostTaps);
        int lod = clampi((int)(LOG2(FMAX(rad * 1.8f / SQRT((float)n), 1.0f)) + 0.5f), 0, MAX_MIPS - 1);
        if (seen) {                             // a long one: as coarse as the gaps between the samples, but not thicker
            float gap = 2.4f * FMAX(rx, ry) / SQRT((float)n), thin = 1.4f * FMIN(rx, ry);
            lod = clampi((int)(LOG2(FMAX(FMAX(FMIN(gap, thin), 0.6f * gap), 1.0f)) + 0.5f), 0, MAX_MIPS - 1);
        }
        int all = clampi((int)LOG2(FMAX(rad, 1.0f)) + 2, 0, MAX_MIPS - 1);
        while (lod > 0 && P->flW[lod] <= 0) lod--;
        while (all > 0 && P->flW[all] <= 0) all--;
        if (!seen && (float)(1 << all) >= rad * 2.0f && P->rainbow <= 0.0f) {
            // no lamp anywhere near: most of the picture, most of the time
            float qx = cx + dx * k, qy = cy + dy * k;
            float4 c = bilinear(in0, P->flOff[all], P->flW[all], P->flW[all], P->flH[all],
                                qx * (float)P->flW[all] / (float)w, qy * (float)P->flH[all] / (float)h);
            if ((c.x + c.y + c.z) * P->ghost[g][2] < 5e-6f) continue;
        }
        float lx = (float)P->flW[lod] / (float)w, ly = (float)P->flH[lod] / (float)h;
        for (i = 0; i < n; i++) {
            // the aperture, filled evenly: samples 0..n of a spiral made for all of them
            int j = i * P->taps / n;
            float edge = P->tap[j][2];
            if (hollow > 0.0f) {
                float r2 = P->tap[j][0] * P->tap[j][0] + P->tap[j][1] * P->tap[j][1];
                edge = SQRT((hollow + (1.0f - hollow) * r2) / FMAX(r2, 1e-6f));
            }
            float ox = P->tap[j][0] * edge * rx, oy = P->tap[j][1] * edge * ry;
            int ch;
            for (ch = 0; ch < 3; ch++) {
                if (P->rainbow <= 0.0f && ch > 0) break;
                float split = 1.0f + P->rainbow * 0.045f * (float)(ch - 1);
                float sx = cx + dx * k * split + ox, sy = cy + dy * ky * split + oy;
                if (sx < 0.0f || sy < 0.0f || sx >= (float)w || sy >= (float)h) continue;
                float4 c = bilinear(in0, P->flOff[lod], P->flW[lod], P->flW[lod], P->flH[lod], sx * lx, sy * ly);
                if (P->rainbow <= 0.0f) s = s + c;
                else if (ch == 0) s.x += c.x;
                else if (ch == 1) s.y += c.y;
                else s.z += c.z;
            }
        }
        float gn = P->ghost[g][2] / (float)n;
        // the coatings' colour at the angle this ghost's lamp shines from
        float lean = FMIN((dx * dx * k * k + dy * dy * ky * ky) * P->invR * P->invR / (s4 * s4), 1.0f);
        o = o + F4(s.x * lerpf(P->ghost[g][3], P->ghost[g][6], lean), s.y * lerpf(P->ghost[g][4], P->ghost[g][7], lean),
                   s.z * lerpf(P->ghost[g][5], P->ghost[g][8], lean), 0.0f) * gn;
    }
    if (P->haloGain > 0.0f) {
        // ring around the source, split into colours when the lens does that
        float hr = P->haloRad * longest;
        int lod = P->flW[2] > 0 ? 2 : 0;
        float lx = (float)P->flW[lod] / (float)w, ly = (float)P->flH[lod] / (float)h;
        float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
        for (i = 0; i < 48; i++) {
            float an = (float)i * 0.1308997f;
            float ca = COS(an) * P->sqx, sa = SIN(an) * P->sqy;
            int ch;
            for (ch = 0; ch < 3; ch++) {
                float rr = hr * (1.0f + (0.05f + 0.06f * P->rainbow) * (float)(1 - ch));
                float sx = fx + ca * rr, sy = fy + sa * rr;
                if (sx < 0.0f || sy < 0.0f || sx >= (float)w || sy >= (float)h) continue;
                float4 c = bilinear(in0, P->flOff[lod], P->flW[lod], P->flW[lod], P->flH[lod], sx * lx, sy * ly);
                if (ch == 0) s.x += c.x;
                else if (ch == 1) s.y += c.y;
                else s.z += c.z;
            }
        }
        o = o + F4(s.x * P->haloR, s.y * P->haloG, s.z * P->haloB, 0.0f) * (P->haloGain / 48.0f);
    }
    out[y * Q->w + x] = o;
}

// Rows that turn a camera's wide colours into linear Rec.709.
FN float4 toRec709(float4 c, int t) {
    if (t == 4)                                                        // DaVinci Wide Gamut
        return F4(1.898615f * c.x - 0.792176f * c.y - 0.106439f * c.z, -0.168949f * c.x + 1.488976f * c.y - 0.320027f * c.z,
                  -0.121539f * c.x - 0.315676f * c.y + 1.437215f * c.z, c.w);
    if (t == 5)                                                        // ARRI Wide Gamut 3
        return F4(1.617523f * c.x - 0.537287f * c.y - 0.080237f * c.z, -0.070573f * c.x + 1.334613f * c.y - 0.264040f * c.z,
                  -0.021102f * c.x - 0.226954f * c.y + 1.248056f * c.z, c.w);
    if (t == 6)                                                        // ARRI Wide Gamut 4
        return F4(1.893123f * c.x - 0.780882f * c.y - 0.112242f * c.z, -0.205700f * c.x + 1.340257f * c.y - 0.134557f * c.z,
                  -0.012706f * c.x - 0.152185f * c.y + 1.164891f * c.z, c.w);
    if (t == 7)                                                        // S-Gamut3.Cine
        return F4(1.626947f * c.x - 0.540139f * c.y - 0.086809f * c.z, -0.178516f * c.x + 1.417941f * c.y - 0.239425f * c.z,
                  -0.044436f * c.x - 0.195920f * c.y + 1.240356f * c.z, c.w);
    if (t == 8)                                                        // ACES AP1
        return F4(1.705051f * c.x - 0.621792f * c.y - 0.083259f * c.z, -0.130256f * c.x + 1.140805f * c.y - 0.010548f * c.z,
                  -0.024003f * c.x - 0.128969f * c.y + 1.152972f * c.z, c.w);
    if (t == 9)                                                        // V-Gamut
        return F4(1.806576f * c.x - 0.695697f * c.y - 0.110879f * c.z, -0.170090f * c.x + 1.305955f * c.y - 0.135865f * c.z,
                  -0.025206f * c.x - 0.154468f * c.y + 1.179674f * c.z, c.w);
    return c;
}

FN float skinMask(float4 c, int t) {
    c = toRec709(c, t);
    float s = c.x + c.y + c.z;
    if (s <= 0.004f) return 0.0f;
    // What skin of every tone has in common is the balance between how much stronger
    // red is than green and green than blue, in stops. Exposure does not change it and
    // flat footage hardly does. Pale and deep skin differ in how strong the colour is.
    float floor_ = 0.002f * s;
    float u = LOG2(FMAX(c.x, floor_) / FMAX(c.y, floor_)), v = LOG2(FMAX(c.y, floor_) / FMAX(c.z, floor_));
    float m = SQRT(u * u + v * v) + 1e-6f;
    float rosy = (v * 0.9744f - u * 0.2250f) / m, yellow = (v * 0.4067f - u * 0.9135f) / m;     // sine of the angle to 13 and 66 degrees
    return smooth(-0.1f, 0.1f, rosy) * (1.0f - smooth(-0.1f, 0.1f, yellow)) * smooth(0.2f, 0.5f, m) * (1.0f - smooth(2.9f, 4.0f, m))
         * smooth(0.004f, 0.03f, s);
}

FN void px_final(ARGS) {
    float4 src = in3[y * Q->srcStride + x];
    int o = y * Q->outStride + x;
    float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
    if (P->view == 1) {
        float line = P->splitPos * (float)P->w, hw = FMAX(P->renderScale, 0.5f);
        if (fx < line - hw) { out[o] = src; return; }
        if (fx <= line + hw) { out[o] = F4(0.9f, 0.9f, 0.9f, src.w); return; }
    }
    if (P->view == 2 || P->view == 5) {
        // first, because here in1 is the depth map and not the glow
        float d = P->hasDepth ? depthClean(in3, in1, P, Q, fx, fy) : 0.0f;
        float4 v = F4(d, d, d, 1.0f);
        if (P->hasDepth && P->view == 2) {
            // what stays sharp is green
            float zf = P->focusPick ? depthRaw(in1, P, P->focusX, P->focusY) : P->focus;
            float s = 1.0f - smooth(P->focusRange, P->focusRange + 0.03f, FABS(zf - d));
            v = F4(d * (1.0f - 0.6f * s), d + (1.0f - d) * 0.35f * s, d * (1.0f - 0.6f * s), 1.0f);
        }
        out[o] = v;
        return;
    }
    float dx = (fx - P->cx) * P->invR, dy = (fy - P->cy) * P->invR;
    float r2 = dx * dx + dy * dy;

    float4 wp = warp(P, fx, fy);
    float sx = wp.x, sy = wp.y;
    int moved = FABS(sx - fx) + FABS(sy - fy) > 0.02f;
    float4 c;
    float caPx = P->ca * SQRT(r2) / P->invR;
    if (FABS(caPx) > 0.05f) {
        // smooth spectrum rather than three separate pictures
        float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
        float wr = 0.0f, wg = 0.0f, wb = 0.0f;
        int i, n = (P->bicubic && FABS(caPx) > 1.0f) ? 7 : 3;
        for (i = 0; i < n; i++) {
            float t = 2.0f * (float)i / (float)(n - 1) - 1.0f;     // -1 red .. 1 blue
            float k = 1.0f - P->ca * t;
            int fine = P->bicubic && (n == 3 || i == 0 || i == 3 || i == 6);     // the ones between only fill in
            float4 v = sharp(in0, P->w, P->w, P->h, P->cx + (sx - P->cx) * k, P->cy + (sy - P->cy) * k, fine);
            float kr = FMAX(-t, 0.0f), kb = FMAX(t, 0.0f), kg = 1.0f - FABS(t);
            s = s + F4(v.x * kr, v.y * kg, v.z * kb, 0.0f);
            wr += kr; wg += kg; wb += kb;
        }
        c = F4(s.x / wr, s.y / wg, s.z / wb, 0.0f);
    } else if (moved) c = sharp(in0, P->w, P->w, P->h, sx, sy, P->bicubic);
    else c = in0[y * P->w + x];
    c.w = 0.0f;

    float4 clean = c;

    if (P->core < 1.0f) {
        float4 g = cubic(in1, P->mipOff[0], P->mipW[0], P->mipW[0], P->mipH[0],
                         sx * (float)P->mipW[0] / (float)P->w, sy * (float)P->mipH[0] / (float)P->h, 1);
        c = c * P->core + g;
    }

    // falloff
    float vr = POW(FMAX(r2, 0.0f), P->vigP);
    float vg = 1.0f / (1.0f + P->vig * vr);
    c = c * (vg * vg);
    clean = clean * (vg * vg);

    // colour cast, centre to edge
    float t = clampf(r2, 0.0f, 1.0f);
    c = F4(c.x * lerpf(P->cR, P->eR, t), c.y * lerpf(P->cG, P->eG, t), c.z * lerpf(P->cB, P->eB, t), 0.0f);

    // stray light: a faint copy of the whole scene spread everywhere
    if (P->veil > 0.0f) {
        int l = MAX_MIPS - 1;
        while (l > 0 && P->mipW[l] <= 0) l--;
        float4 v = cubic(in1, P->mipOff[l], P->mipW[l], P->mipW[l], P->mipH[l],
                         fx * (float)P->mipW[l] / (float)P->w, fy * (float)P->mipH[l] / (float)P->h, 1);
        v = F4(v.x / P->glowW[l][0], v.y / P->glowW[l][1], v.z / P->glowW[l][2], 0.0f);
        float vl = luma(v);
        c = c * (1.0f - 0.5f * P->veil) + F4(lerpf(vl, v.x, 0.4f) * P->veilR, lerpf(vl, v.y, 0.4f) * P->veilG,
                                            lerpf(vl, v.z, 0.4f) * P->veilB, 0.0f) * P->veil;
    }
    if (P->contrast != 0.0f) {
        // each colour on its own: light that strays inside a lens washes out colour as well
        float k = FMAX(P->contrast, -0.6f);
        // Below black it does the same, turned around.
        c = F4(c.x * POW(FMAX(FABS(c.x), 1e-5f) / 0.18f, k), c.y * POW(FMAX(FABS(c.y), 1e-5f) / 0.18f, k),
               c.z * POW(FMAX(FABS(c.z), 1e-5f) / 0.18f, k), 0.0f);
    }

    float sk = 0.0f;
    if (P->skin > 0.0f || P->view == 3) {
        sk = skinMask(clean, P->transfer);
        if (P->view == 3) { out[o] = F4(sk, sk, sk, 1.0f); return; }
        // keep the lens's light on faces, but the camera's skin colour; where stray light
        // covers a dark place, that light is most of what there is, so it stays as it is
        float lc = luma(c), ls = luma(clean);
        if (ls > 1e-5f && lc > 0.0f) {
            sk *= P->skin * FMIN(2.0f * ls / lc, 1.0f);
            c = c * (1.0f - sk) + clean * (sk * lc / ls);
        }
    }

    // coloured glass in front: a choice, so skin protection leaves it alone
    float gs = gradAt(P, fx / (float)P->w, fy / (float)P->h);
    c = F4(c.x * lerpf(1.0f, P->grR, gs), c.y * lerpf(1.0f, P->grG, gs), c.z * lerpf(1.0f, P->grB, gs), 0.0f);

    float4 fl = F4(0.0f, 0.0f, 0.0f, 0.0f);
    if (P->flaresOn)
        fl = cubic(in2, 0, P->flW[0], P->flW[0], P->flH[0],
                   fx * (float)P->flW[0] / (float)P->w, fy * (float)P->flH[0] / (float)P->h, 1);
    fl.w = 0.0f;
    c = P->view == 4 ? fl : c + fl;              // the lines have been through the grads already
    if (P->desat > 0.0f) {
        float l = luma(c);
        c = F4(lerpf(c.x, l, P->desat), lerpf(c.y, l, P->desat), lerpf(c.z, l, P->desat), 0.0f);
    }
    c = F4(c.x * P->fR, c.y * P->fG, c.z * P->fB, 0.0f);

    c = compressHi(c, P->hiT, P->hiK);
    c = encode(c, P->transfer);
    c.w = src.w;
    out[o] = c;
}

// Small display-like copy of the frame for the depth map.
FN void px_shrink(ARGS) {
    float4 s = F4(0.0f, 0.0f, 0.0f, 0.0f);
    int i, j;
    float bx = (float)Q->inW / (float)Q->w, by = (float)Q->inH / (float)Q->h;
    for (j = 0; j < 4; j++)
        for (i = 0; i < 4; i++) {
            float4 c = bilinear(in0, 0, Q->srcStride, Q->inW, Q->inH,
                                ((float)x + ((float)i + 0.5f) * 0.25f) * bx, ((float)y + ((float)j + 0.5f) * 0.25f) * by);
            s = s + F4(clampf(finite0(c.x), -1.0f, 100.0f), clampf(finite0(c.y), -1.0f, 100.0f), clampf(finite0(c.z), -1.0f, 100.0f), 0.0f);
        }
    s = decode(s * 0.0625f, P->transfer);
    float k = Q->a;
    s = F4(FMAX(s.x, 0.0f) * k, FMAX(s.y, 0.0f) * k, FMAX(s.z, 0.0f) * k, 0.0f);
    if (P->transfer > 3 || P->transfer == 0)       // scene light: roll highlights off
        s = F4(s.x / (1.0f + 0.25f * s.x), s.y / (1.0f + 0.25f * s.y), s.z / (1.0f + 0.25f * s.z), 0.0f);
    s = encode(s, 3);
    out[y * Q->w + x] = F4(clampf(s.x, 0.0f, 1.0f), clampf(s.y, 0.0f, 1.0f), clampf(s.z, 0.0f, 1.0f), 1.0f);
}

// Hosts that keep pictures as blue, green, red, alpha, in 32-bit or 16-bit
// floats, top row first. Q->step is 1 for 16-bit. Half floats are packed by
// hand, so this needs no device extension.
FN float halfToFloat(unsigned int h) {
    int e = (int)((h >> 10) & 31u);
    float m = (float)(h & 1023u), v;
    if (e == 0) v = m * 5.9604645e-8f;
    else if (e == 31) v = m > 0.0f ? 0.0f : 65504.0f;
    else v = (1024.0f + m) * (float)(1 << e) * 2.9802322e-8f;
    return (h & 32768u) ? -v : v;
}
FN unsigned int floatToHalf(float f) {
    unsigned int s = f < 0.0f ? 32768u : 0u;
    float a = FABS(finite0(f)) * 16384.0f;
    int e = 1;
    if (a < 1.0f) return s | (unsigned int)(a * 1024.0f + 0.5f);
    while (a >= 2.0f) { a = a * 0.5f; e++; }
    // rounding up may carry into the exponent, which is right, except at the very top
    unsigned int r = ((unsigned int)e << 10) + (unsigned int)((a - 1.0f) * 1024.0f + 0.5f);
    return s | (r > 31743u ? 31743u : r);
}
FN void px_load(ARGS) {
    int i = (Q->h - 1 - y) * Q->inStride + x;
    if (Q->step) {
        GLOBAL const unsigned int* p = (GLOBAL const unsigned int*)in0;
        unsigned int bg = p[2 * i], ra = p[2 * i + 1];
        out[y * Q->outStride + x] = F4(halfToFloat(ra & 65535u), halfToFloat(bg >> 16), halfToFloat(bg & 65535u), halfToFloat(ra >> 16));
    } else {
        float4 c = in0[i];
        out[y * Q->outStride + x] = F4(c.z, c.y, c.x, c.w);
    }
}
FN void px_store(ARGS) {
    float4 c = in0[y * Q->inStride + x];
    int i = (Q->h - 1 - y) * Q->outStride + x;
    if (Q->step) {
        GLOBAL unsigned int* p = (GLOBAL unsigned int*)out;
        p[2 * i] = floatToHalf(c.z) | (floatToHalf(c.y) << 16);
        p[2 * i + 1] = floatToHalf(c.x) | (floatToHalf(c.w) << 16);
    } else {
        out[i] = F4(c.z, c.y, c.x, c.w);
    }
}

ENTRY(prep)
ENTRY(down)
ENTRY(bokeh)
ENTRY(aberr)
ENTRY(merge)
ENTRY(scale)
ENTRY(up)
ENTRY(bright)
ENTRY(streak)
ENTRY(tint)
ENTRY(ghost)
ENTRY(final)
ENTRY(shrink)
ENTRY(load)
ENTRY(store)
ENTRY(crowd)
ENTRY(coc)
ENTRY(peak)
ENTRY(place)
ENTRY(seek)
