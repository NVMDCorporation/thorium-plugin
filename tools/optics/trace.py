#!/usr/bin/env python3
"""Traces light through the published lens designs in data/designs.txt.

usage: trace.py [design[/closed] ...]      prints what each design does
       bake.py uses this file to write data/optics.txt

Everything is focused at infinity, and wide open unless `closed` says how many
stops the iris is closed. Lengths are in millimetres. The picture is a 16:9 frame, `width` wide.
"""
import copy
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
DESIGNS = os.path.join(HERE, "..", "..", "data", "designs.txt")
RGB = (0.610, 0.540, 0.465)          # micrometres
BINS = 16


class Surface:
    def __init__(self, c, d, nd, vd, r, asph=()):
        self.c, self.d, self.nd, self.vd, self.r = c, d, nd, vd, r
        self.conic = asph[0] if asph else 0.0
        self.a = list(asph[1:])
        self.stop = False

    def index(self, um):
        """Cauchy's formula through nd and the Abbe number."""
        if self.nd == 1:
            return 1.0
        b = (self.nd - 1) / self.vd / (0.4861 ** -2 - 0.6563 ** -2)
        return self.nd + b * (um ** -2 - 0.5876 ** -2)

    def sag(self, h2):
        root = np.sqrt(np.maximum(1 - (1 + self.conic) * self.c ** 2 * h2, 1e-9))
        z = self.c * h2 / (1 + root)
        dz = 0.5 * self.c / root                       # by h squared
        for k, a in enumerate(self.a):
            z = z + a * h2 ** (k + 2)
            dz = dz + a * (k + 2) * h2 ** (k + 1)
        return z, dz


class Design:
    def __init__(self, head):
        cells = [c.strip() for c in head[len("@design"):].split("|")]
        self.id, self.patent, self.name = cells[:3]
        spec = dict(kv.split("=") for kv in cells[3].split())
        self.f, self.n, self.image = (float(spec[k]) for k in ("f", "n", "image"))
        self.surfaces = []
        self.guessed = False                # glass colours not given

    def slower(self, n):
        """The drawing of a slower lens: a smaller iris in glass that is smaller too, but less so."""
        for s in self.surfaces:
            s.r *= min(self.n / n, 1) ** (1 if s.stop else 0.5)
        self.n = max(n, self.n)

    def close(self, stops):
        """The iris closed by some stops; the glass keeps its size."""
        share = 2 ** (-stops / 2)
        first = paraxial_pupil(self)
        for s in self.surfaces:
            if s.stop:
                # an iris drawn wider than the light it lets through does nothing at first
                s.r = min(s.r, first) * share
        self.n /= share


def load(path=DESIGNS):
    """The designs by id, and for each of our lenses the cells of its @lens line."""
    out, lenses = {}, []
    d = None
    for line in open(path, encoding="utf-8"):
        if line.startswith("# the patent gives no dispersion"):
            d.guessed = True
        line = line.split("#")[0].strip()
        if not line:
            continue
        if line.startswith("@lens"):
            cells = [c.strip() for c in line[len("@lens"):].split("|")]
            lenses.append(cells + [""] * (7 - len(cells)))
            continue
        if line.startswith("@design"):
            d = Design(line)
            out[d.id] = d
            continue
        c = line.split()
        if c[0] == "stop":
            s = Surface(0, float(c[1]), 1, 0, float(c[2]) / 2)
            s.stop = True
        else:
            radius = math.inf if c[0] == "flat" else float(c[0])
            glass = c[2] != "air"
            s = Surface(1 / radius, float(c[1]), float(c[2]) if glass else 1, float(c[3]) if glass else 0,
                        float(c[4]) / 2, [float(x) for x in c[5:]])
        d.surfaces.append(s)
    return out, lenses


def paraxial_pupil(design):
    """How high in the iris the widest ray that gets through on the axis passes."""
    p, k, _ = fill(design, 0, 201)
    _, _, stop, ok = trace(design, p, k, RGB[1])
    return float(np.sqrt((stop[:, ok] ** 2).sum(0)).max())


def bundle(design, angle, grid=81):
    """Rays from a far point `angle` degrees off axis, filling what gets through."""
    for coarse in (41, 161):                             # a small iris behind a wide front needs a finer look
        p, k, cell = fill(design, angle, coarse)
        _, _, _, ok = trace(design, p, k, RGB[1])
        if ok.sum() > 30:
            break
    if ok.sum() < 3:
        return fill(design, angle, grid)
    edge = 1.5 * math.sqrt(cell / math.cos(math.radians(angle)))
    y = p[1] + first_reach(design, angle) * math.sin(math.radians(angle))
    return fill(design, angle, grid, (p[0][ok].min() - edge, p[0][ok].max() + edge, y[ok].min() - edge, y[ok].max() + edge))


def first_reach(design, angle):
    return design.surfaces[0].r / max(math.cos(math.radians(angle)), 0.2)


def fill(design, angle, grid, box=None):
    """Rays through the front lens, or a part of it."""
    r = design.surfaces[0].r * 1.02
    x0, x1, y0, y1 = box or (-r, r, -r, r)
    half = max(x1 - x0, y1 - y0) / 2                     # square cells
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    x, y = np.meshgrid(cx + np.linspace(-half, half, grid), cy + np.linspace(-half, half, grid))
    keep = x ** 2 + y ** 2 <= r * r
    p = np.stack([x[keep], y[keep], np.zeros(keep.sum())])
    a = math.radians(angle)
    k = np.zeros_like(p)
    k[1], k[2] = math.sin(a), math.cos(a)
    p = p - k * first_reach(design, angle)               # start in front of a bulging lens
    return p, k, (2 * half / (grid - 1)) ** 2 * math.cos(a)


def trace(design, p, k, um):
    """Rays just behind the last surface, their height in the stop, and who made it."""
    p, k = p.copy(), k.copy()
    ok = np.ones(p.shape[1], bool)
    n0, z = 1.0, 0.0
    at_stop = None
    with np.errstate(all="ignore"):
        for s in design.surfaces:
            t = (z - p[2]) / k[2]
            q = p + k * t
            if s.c and not s.a and not s.conic:          # a sphere has an exact answer
                e = 1 / s.c
                m = p[0] * k[0] + p[1] * k[1] + (p[2] - z - e) * k[2]
                o2 = p[0] ** 2 + p[1] ** 2 + (p[2] - z - e) ** 2 - e * e
                root = np.sqrt(np.maximum(m * m - o2, 0))
                q = p + k * (-m - root if e > 0 else -m + root)
                ok &= m * m > o2
            for _ in range(8 if s.a or s.conic else 0):
                sag, slope = s.sag(q[0] ** 2 + q[1] ** 2)
                g = q[2] - z - sag                       # Newton's method along the ray
                gk = k[2] - 2 * slope * (q[0] * k[0] + q[1] * k[1])
                q = q - k * (g / gk)
            h2 = q[0] ** 2 + q[1] ** 2
            ok &= np.isfinite(h2) & (h2 <= s.r ** 2 * 1.0001)
            ok &= 1 - (1 + s.conic) * s.c ** 2 * h2 > 0
            if s.stop:
                at_stop = q[:2].copy()
            n1 = s.index(um)
            if n1 != n0:
                _, slope = s.sag(h2)
                nv = np.stack([-2 * slope * q[0], -2 * slope * q[1], np.ones_like(h2)])
                nv /= np.sqrt((nv ** 2).sum(0))
                mu = n0 / n1
                ci = (nv * k).sum(0)
                cos2 = 1 - mu ** 2 * (1 - ci ** 2)
                ok &= cos2 > 0
                k = mu * k + (np.sqrt(np.maximum(cos2, 0)) - mu * ci) * nv
            p, n0 = q, n1
            z += s.d
    return p, k, at_stop, ok


def meet(p, k, z):
    return p[:2] + k[:2] * ((z - p[2]) / k[2])


def best_focus(p, k, around):
    """Where the bundle is smallest, by least squares."""
    a = meet(p, k, around)
    s = k[:2] / k[2]
    a = a - a.mean(1, keepdims=True)
    s = s - s.mean(1, keepdims=True)
    return around - (a * s).sum() / (s * s).sum()


def paraxial(design, um):
    """Focal length, and the plane where a thin bundle meets."""
    h = design.surfaces[0].r * 0.01
    p = np.array([[0.0], [h], [-1.0]])
    k = np.array([[0.0], [0.0], [1.0]])
    p, k, _, ok = trace(design, p, k, um)
    u = k[1, 0] / k[2, 0]
    return -h / u, p[2, 0] - p[1, 0] / u


GRID = 41
SPAN = 1.35


def outlines(design, field, angles):
    """The disc that a far lamp makes when the lens is focused near: the part of the lens
    that passes its light, seen from the scene. One picture per place in the field,
    in units of the disc's radius in the middle; up is towards the middle of the picture."""
    p, k, _ = bundle(design, 0)
    _, _, _, ok = trace(design, p, k, RGB[1])
    radius = np.sqrt((p[:2, ok] ** 2).sum(0)).max()
    g = np.linspace(-SPAN, SPAN, GRID)
    x, y = (v.ravel() * radius for v in np.meshgrid(g, g))
    out = []
    for r, a in zip(field, angles):
        p, k, _ = bundle(design, a, 61)
        _, _, _, ok = trace(design, p, k, RGB[1])
        high = (p - k * (p[2] / k[2]))[1, ok]                    # where they cross the plane of the front
        q = np.stack([x, y + (high.max() + high.min()) / 2, np.zeros_like(x)])
        way = np.repeat(k[:, :1], len(x), 1)
        _, _, _, ok = trace(design, q - way * first_reach(design, a), way, RGB[1])
        out.append((r, ok.reshape(GRID, GRID).astype(float)))
    return out


def drawn(r, shape):
    """The same disc as the engine draws it: a circle clipped by the front and the back of the barrel."""
    cat, catr, cut, cutr, grow = shape
    g = np.linspace(-SPAN, SPAN, GRID)
    x, y = np.meshgrid(g, g)

    def within(radius, dy):
        return np.clip((radius - np.hypot(x, y + dy)) * GRID / (2 * SPAN) + 0.5, 0, 1)
    return within(1 + grow * r * r, 0) * within(catr, -cat * r) * within(cutr, cut * r)


def alike(a, b):
    """Shared area over covered area, 1 for the same shape wherever it lies."""
    return max(np.minimum(m, b).sum() / np.maximum(m, b).sum() for m in (np.roll(a, s, 0) for s in range(-9, 10)))


def fit_clips(discs):
    """The engine's five numbers for a set of outlines, and how well they do."""
    def score(p):
        return sum(r * alike(drawn(r, p), t) for r, t in discs) / sum(r for r, _ in discs) - 0.01 * abs(p[4])
    best = None
    for start in ((0.3, 1.3, 0.5, 1, 0), (0.4, 1.4, 1, 1.6, 0.1), (0.6, 1.2, 0.2, 1, 0)):
        p, step = np.array(start, float), 0.4
        v = score(p)
        while step > 0.03:
            better = False
            for i in range(5):
                for sign in (1, -1):
                    q = p.copy()
                    q[i] += sign * step * (0.5 if i == 4 else 1)
                    if min(q[0], q[2]) < 0 or min(q[1], q[3]) < 0.95 or max(q[1], q[3]) > 2.2 or not -0.3 <= q[4] <= 0.6:
                        continue
                    w = score(q)
                    if w > v + 1e-4:
                        p, v, better = q, w, True
            if not better:
                step /= 2
        if best is None or v > best[0]:
            best = v, p
    return best[1], best[0]


def solve(fn, lo, hi):
    up = fn(hi) > fn(lo)
    for _ in range(50):
        m = (lo + hi) / 2
        if (fn(m) > 0) == up:
            hi = m
        else:
            lo = m
    return (lo + hi) / 2


def fit_two(x, y, a, b):
    """Least squares for y = ka * a(x) + kb * b(x)."""
    m = np.stack([a(x), b(x)], 1)
    return np.linalg.lstsq(m, y, rcond=None)[0]


def analyse(design, width=36.0, clips=True):
    """What the lens does to a 16:9 picture `width` mm wide, in the engine's own terms."""
    half = width * math.hypot(1, 9 / 16) / 2
    px = 1920 / width
    green = RGB[1]
    f, zp = paraxial(design, green)
    out = {"f": f}

    p, k, _ = bundle(design, 0)
    p, k, stop, ok = trace(design, p, k, green)
    p, k, stop = p[:, ok], k[:, ok], stop[:, ok]
    z0 = best_focus(p, k, zp)
    axis = meet(p, k, z0)
    axis_cell = bundle(design, 0)[2]
    out["n"] = f / (2 * math.sqrt(ok.sum() * axis_cell / math.pi))
    out["spot"] = math.sqrt((axis ** 2).sum(0).mean()) * px
    base = ok.sum() * axis_cell

    # ---- the blurred disc, behind and in front of the focus
    radius = 0.5 * width / 36
    cone = np.sqrt((k[:2] ** 2).sum(0)).max()
    defocus = radius / (cone / math.sqrt(1 - cone ** 2))
    discs = []
    for side in (1, -1):
        rows, edge = [], None
        order = (1, 0, 2)
        for c in order:
            a, b, _ = bundle(design, 0, 241)
            a, b, _, good = trace(design, a, b, RGB[c])
            h = np.sqrt((meet(a[:, good], b[:, good], z0 + side * defocus) ** 2).sum(0))
            if edge is None:
                edge = np.quantile(h, 0.995)
            q = np.minimum((h / edge) ** 2, 0.9999)
            rows.append(np.histogram(q, bins=BINS, range=(0, 1))[0] / good.sum() * BINS)
        discs.append([rows[order.index(c)] for c in range(3)])
    out["disc"] = discs

    # ---- off axis
    limit = 0.98
    angles = [a for a in np.linspace(0, 89, 90)]
    heights = []
    for a in angles:
        q, w, _ = bundle(design, a, 31)
        q, w, _, good = trace(design, q, w, green)
        if good.sum() < 6:
            break
        heights.append(np.median(meet(q[:, good], w[:, good], z0)[1]))
        if abs(heights[-1]) > half * 1.05:
            break
    heights = np.abs(np.array(heights))
    reach = heights[-1] / half
    out["reach"] = min(reach, 1.0)
    field = np.linspace(0.2, min(reach, 1.0) * limit, 6)
    turn = [float(np.interp(r * half, heights, angles[: len(heights)])) for r in field]

    rows = []
    for r, a in zip(field, turn):
        spots = []
        for um in RGB:
            q, w, cell = bundle(design, a)
            q, w, st, good = trace(design, q, w, um)
            spots.append((q[:, good], w[:, good], st[:, good], good.sum() * cell))
        q, w, st, area = spots[1]
        here = meet(q, w, z0)
        zc = best_focus(q, w, z0)
        there = meet(q, w, zc)
        ys = [np.median(meet(s[0], s[1], z0)[1]) for s in spots]
        sharp = there - np.median(there, 1, keepdims=True)
        # rays that lie across the radius of the picture meet at another depth than those along it
        lies = []
        for i in (0, 1):
            m, n = here[i] - here[i].mean(), w[i] / w[2]
            n = n - n.mean()
            lies.append(-(m * n).sum() / (n * n).sum())
        rows.append(dict(
            r=r, tan=math.tan(math.radians(a)), y=abs(np.median(here[1])), area=area,
            pupil=area / math.cos(math.radians(a)) / base, ca=(abs(ys[0]) - abs(ys[2])) / 2 / abs(ys[1]),
            shift=(z0 - zc) / (2 * out["n"]) * px,
            tangential=sharp[0].std() * 2 * px, radial=sharp[1].std() * 2 * px,
            coma=(sharp[1].mean() / 0.3) * px * np.sign(np.median(here[1])),
            wide=abs(defocus - lies[0]), deep=abs(defocus - lies[1]),
            turn=-lies[0] / defocus * radius * px, lean=-lies[1] / defocus * radius * px))
    r = np.array([x["r"] for x in rows])

    ideal = np.array([f * x["tan"] / half for x in rows])
    k1, k2 = fit_two(r, ideal / r - 1, lambda x: x ** 2, lambda x: x ** 4)
    out["k1"], out["k2"] = k1, k2
    out["bend"] = r[-1] / ideal[-1] - 1
    out["ca"] = 1000 * float(np.sum([x["ca"] * x["r"] for x in rows]) / r.sum())

    # light per picture area, from the light entering and how much angle a ring of picture covers
    y = np.concatenate([[0], r * half])
    t = np.concatenate([[0], np.arctan([x["tan"] for x in rows])])
    area0 = base
    light = []
    for i, x in enumerate(rows):
        e = 1e-3
        dt = np.interp(x["r"] * half + e, heights, np.radians(angles[: len(heights)])) - \
            np.interp(x["r"] * half - e, heights, np.radians(angles[: len(heights)]))
        light.append(x["area"] / area0 * math.sin(t[i + 1]) * dt / (2 * e) / (x["r"] * half) * f * f)
    light = np.clip(light, 0.01, 1)
    out["light"] = light
    drop = np.maximum(1 / np.sqrt(light) - 1, 1e-4)
    good = r > 0.35
    slope_, inter = np.polyfit(np.log(r[good]), np.log(drop[good]), 1, w=np.sqrt(drop[good]))
    out["vigp"] = float(np.clip(slope_ / 2, 0.5, 4))
    out["vig"] = float((drop * r ** 4).sum() / (r ** (2 * out["vigp"] + 4)).sum())

    if clips:
        shape, out["alike"] = fit_clips(outlines(design, field, turn))
        out.update(zip(("cat", "catr", "cut", "cutr", "grow"), (float(v) for v in shape)))
    # swirl: (1 + s r2)(1 + 0.35 s r2) is how much wider than deep a disc gets
    sw = []
    for x in rows:
        ratio = x["wide"] / max(x["deep"], 1e-3)
        ratio = min(max(ratio, 0.4), 6)
        sw.append(solve(lambda s: (1 + s) * (1 + 0.35 * s) - ratio, -0.6, 8) / x["r"] ** 2 * x["r"] ** 4)
    out["swirl"] = float(np.sum(sw) / (r ** 4).sum())

    def grow(values, power):
        return float((np.array(values) * r ** power).sum() / (r ** (2 * power)).sum())
    # the same as lengths that do not depend on how blurred the background is
    out["turn"] = grow([x["turn"] for x in rows], 2)
    out["lean"] = grow([x["lean"] for x in rows], 2)
    out["field"] = grow([x["shift"] for x in rows], 2)
    axial = out["spot"] * math.sqrt(2)
    side = [max(x["tangential"] - axial, 0) for x in rows]
    along = [max(x["radial"] - axial, 0) for x in rows]
    out["soft"] = grow(np.minimum(side, along), 3)
    big = grow(np.maximum(side, along), 3)
    out["astig"] = min(max(big / max(out["soft"], 0.5) - 1, 0), 3) * (1 if grow(along, 3) >= grow(side, 3) else 0.5)
    out["coma"] = grow([x["coma"] for x in rows], 2)
    out["rows"] = rows
    return out


# ---------------------------------------------------------------- reflections

def coat(n, um, kind, seed, lean=0.0):
    """Share of light a surface next to air throws back. `lean` is the sine of the angle in air:
    light that comes in at an angle sees a thinner coating, and its colour changes."""
    if kind == "none" or n == 1:
        return ((n - 1) / (n + 1)) ** 2
    layer = 1.38                                       # magnesium fluoride, a quarter wave thick
    peak = (0.50, 0.54, 0.47, 0.58, 0.52, 0.45)[seed % 6]
    r1, r2 = (1 - layer) / (1 + layer), (layer - n) / (layer + n)
    upright = math.sqrt(1 - min(lean / layer, 0.95) ** 2)
    phase = math.pi * peak / um * upright
    single = (r1 * r1 + r2 * r2 + 2 * r1 * r2 * math.cos(phase)) / (1 + (r1 * r2) ** 2 + 2 * r1 * r2 * math.cos(phase))
    if kind == "single":
        return single
    tint = 0.5 + 0.5 * math.cos(2 * math.pi * (um - peak * upright) / 0.16)
    return 0.0015 + 0.0045 * tint                      # several layers: little, but strongly coloured


def ghosts(design, coating="single", width=36.0, count=24):
    """Images of a lamp made by two reflections inside the lens, brightest first.

    Linear optics: each is a disc whose centre moves with the lamp and whose
    size does not. Returns (lamp position / ghost position, radius / width, rgb,
    radius if only the iris limited it, rgb for a lamp in the corner of the picture),
    with rgb the light per area for a lamp of 1.
    """
    s = design.surfaces
    um = RGB[1]
    index = [1.0] + [x.index(um) for x in s]
    bend = [x.c + 0.0 for x in s]
    _, zp = paraxial(design, um)
    total = sum(x.d for x in s[:-1])
    last = zp - total
    stop = next(i for i, x in enumerate(s) if x.stop)

    def move(d):
        return np.array([[1, d], [0, 1]])

    def refract(i, back):
        n0, n1 = (index[i + 1], index[i]) if back else (index[i], index[i + 1])
        c = -bend[i] if back else bend[i]
        return np.array([[1, 0], [-(n1 - n0) / n1 * c, n0 / n1]])

    def mirror(i, back):
        # `back` is the way the light travels before it hits
        c = -bend[i] if back else bend[i]
        return np.array([[1, 0], [2 * c, 1]])

    def share(i, wave, lean=0.0):
        a, b = 1.0 if i == 0 else s[i - 1].index(wave), s[i].index(wave)
        if a == b:
            return 0.0
        if a == 1 or b == 1:
            return coat(max(a, b), wave, coating, i, lean)
        return ((a - b) / (a + b)) ** 2                # cemented, nothing to coat

    main = np.eye(2)
    for i in range(len(s)):
        main = (move(s[i].d) if i < len(s) - 1 else np.eye(2)) @ refract(i, False) @ main
    main = move(last) @ main
    found = []
    for second in range(len(s)):
        for first in range(second + 1, len(s)):
            strength = np.array([share(first, w) * share(second, w) for w in RGB])
            if strength.max() <= 1e-7:
                continue
            m, h, hits = np.eye(2), None, []

            def step(x):
                nonlocal m
                m = x @ m
            clips = []

            def mark(i):
                clips.append((m[0].copy(), s[i].r, i))
                return m[0].copy()
            for i in range(first):
                row = mark(i)
                if i == stop:
                    h = row
                step(refract(i, False))
                step(move(s[i].d))
            mark(first)
            hits.append((m.copy(), bend[first], index[first], first))
            step(mirror(first, False))
            for i in range(first - 1, second, -1):
                step(move(s[i].d))
                row = mark(i)
                if h is None and i == stop:
                    h = row
                step(refract(i, True))
            step(move(s[second].d))
            mark(second)
            hits.append((m.copy(), -bend[second], index[second + 1], second))
            step(mirror(second, True))
            step(move(s[second].d))
            for i in range(second + 1, len(s)):
                row = mark(i)
                if h is None and i == stop:
                    h = row
                step(refract(i, False))
                if i < len(s) - 1:
                    step(move(s[i].d))
            step(move(last))
            # heights at the front that reach through every opening, for a lamp on the axis
            y1 = min(r / max(abs(row[0]), 1e-6) for row, r, _ in clips)
            y1 = min(y1, s[0].r)
            iris = min([s[stop].r / max(abs(row[0]), 1e-6) for row, r, i in clips if i == stop] or [1e6])
            limit = min(clips, key=lambda c: c[1] / max(abs(c[0][0]), 1e-6))[0]
            a, b = m[0]
            centre = b - a * limit[1] / limit[0] if abs(limit[0]) > 1e-6 else b
            image = main[0][1]                         # where the lamp itself lands, per angle
            radius = max(abs(a) * y1, 0.004 * width)
            if abs(centre) < 1e-6:
                continue
            k = image / centre
            share_in = (y1 / (design.f / design.n / 2)) ** 2 / (radius / width) ** 2 / math.pi
            # a lamp in the corner: the middle of its light, and how it leans where it is thrown back
            slope = width * math.hypot(1, 9 / 16) / 2 / design.f
            high = -limit[1] / limit[0] * slope if abs(limit[0]) > 1e-6 else 0.0
            corner = np.ones(3)
            for at, c, n, i in hits:
                y, u = at @ np.array([high, slope])
                lean = min(abs(math.sin(math.atan(u + y * c))) * n, 0.9)
                corner = corner * [share(i, w, lean) for w in RGB]
            found.append((k, radius / width, strength * share_in, max(iris * abs(a), radius) / width, corner * share_in))
    found.sort(key=lambda g: -g[2].max())
    return found[:count]


def main():
    all_, _ = load()
    for arg in sys.argv[1:] or all_:
        name, _, closed = arg.partition("/")
        d = copy.deepcopy(all_[name])
        if closed:
            d.close(float(closed))
        width = 36.0 * d.image / 43.2
        a = analyse(d, width)
        print(f"{arg:13} f {a['f']:6.1f}/{d.f:<5g} N {a['n']:.2f}/{d.n:<4g} spot {a['spot']:5.1f} reach {a['reach']:.2f} bend {100 * a['bend']:+5.1f}% "
              f"k {a['k1']:+.3f} {a['k2']:+.3f} ca {a['ca']:+5.2f} vig {a['vig']:.2f}^{a['vigp']:.1f} light {a['light'][-1]:.2f} cat {a['cat']:.2f} "
              f"swirl {a['swirl']:+.2f} field {a['field']:+6.1f} soft {a['soft']:5.1f} astig {a['astig']:.1f} coma {a['coma']:+5.1f}")
        if len(sys.argv) > 1:
            for side in a["disc"]:
                print("   disc", " ".join(f"{x:.2f}" for x in side[1]))
            for g in ghosts(d)[:8]:
                print(f"   ghost {g[0]:+7.2f} r {g[1]:.3f}  {g[2][0]:.3f} {g[2][1]:.3f} {g[2][2]:.3f}  iris {g[3]:.3f}")


if __name__ == "__main__":
    main()
