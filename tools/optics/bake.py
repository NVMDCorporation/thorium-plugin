#!/usr/bin/env python3
"""Works out every lens in data/designs.txt and writes data/optics.txt.

The slow part of the physics happens here, once. The plugin only reads the
results, so a traced lens is as fast to preview as any other.
Needs Python 3 and numpy.
"""
import copy
import os
from concurrent.futures import ProcessPoolExecutor

import numpy as np

import trace

OUT = os.path.join(trace.HERE, "..", "..", "data", "optics.txt")
HEAD = """# Written by tools/optics/bake.py from designs.txt. Do not edit by hand.
# One line per lens: traits as in lenses.txt, then
#   back, front   light across a blurred disc behind and in front of the focus,
#                 in 16 rings of equal area, centre first: red,green,blue
#   ghost         reflections: lamp position / ghost position, radius / picture
#                 width, brightness in red, green and blue (brightest = 1), the
#                 same for a lamp in the corner, and the radius if only the
#                 iris limited it
# A line with +1 .. +4 after the id is the same lens with the iris closed that
# many stops. It has only what changes with the iris.
"""
STOPS = 5
KEYS = {"k1": 4, "k2": 4, "ca": 2, "vig": 3, "vigp": 2, "cat": 2, "catr": 2, "cut": 2, "cutr": 2, "grow": 2, "turn": 1, "lean": 1, "field": 2, "soft": 2, "astig": 2, "coma": 2}
FIXED = ("k1", "k2", "ca", "cat", "catr", "cut", "cutr", "grow")                  # the same at every stop
LIMITS = {"field": 30, "soft": 14, "coma": 9, "ca": 4, "turn": 60, "lean": 60}


def ring(rows, guessed):
    a = np.array(rows)
    if guessed:
        a = np.repeat(a[1:2], 3, 0)
    pad = np.pad(a, ((0, 0), (1, 1)), mode="edge")
    a = (pad[:, :-2] + 2 * pad[:, 1:-1] + pad[:, 2:]) / 4         # counting noise
    a = np.minimum(a, 3)
    a /= a.mean(1, keepdims=True)
    return ";".join(",".join(f"{v:.2f}" for v in a[:, i]) for i in range(a.shape[1]))


def work(job):
    cells, design, closed = job
    design = copy.deepcopy(design)                                 # jobs share it
    name, _, mm, width, coating, _, keep = cells
    if "/" in mm:                                                  # not as fast as the design
        mm, n = mm.split("/")
        design.slower(float(n))
    if closed:
        design.close(closed)
    # the same drawing made larger or smaller: only the picture's size against it matters
    own = float(width) * design.f / float(mm)
    a = trace.analyse(design, own, not closed)
    traits = {}
    for key, digits in KEYS.items():
        if key in keep.split() or (key == "ca" and design.guessed) or (closed and key in FIXED):
            continue
        v = float(a[key])
        top = LIMITS.get(key)
        if top is not None:
            v = min(max(v, -top), top)
        traits[key] = f"{v:.{digits}f}"
    if "turn" in traits:
        traits["swirl"] = "0"                                      # that is the estimate for lenses without a design
    faces = sum((a == 1) != (b == 1) for a, b in zip([1.0] + [x.nd for x in design.surfaces], [x.nd for x in design.surfaces]))
    if "coats" not in keep.split():                                # several layers colour the light a quarter as much
        traits["coats"] = f"{faces * {'none': 0, 'single': 1, 'multi': 0.25}[coating]:g}"
    line = f"{name}{f'+{closed}' if closed else ''} " + " ".join(f"{k}={v}" for k, v in traits.items())
    line += f" back={ring(a['disc'][0], design.guessed)} front={ring(a['disc'][1], design.guessed)}"
    if closed:
        return line                                                # the engine closes the ghosts itself
    found = []
    for k, r, rgb, iris, corner in trace.ghosts(design, coating, own, 60):
        iris = max(iris, 0.007)
        r = max(r, 0.007)
        if abs(k) * r > 0.35 or abs(k) > 12 or abs(k) < 0.15 or r > 0.45:
            continue                                               # spread over everything, or never in view
        found.append((k, r, rgb, min(iris, 9), np.minimum(corner, 4 * rgb.max())))
    # the ones that show the most: bright, and not a dot
    found.sort(key=lambda g: -g[2].max() ** 0.5 * g[1] ** 0.5)
    found = found[:16]
    top = max([g[2].max() for g in found] or [1])
    ghosts = ";".join(f"{k:.2f},{r:.3f}," + ",".join(f"{v / top:.4f}" for v in (*rgb, *corner)) + f",{iris:.3f}" for k, r, rgb, iris, corner in found)
    if ghosts:
        line += f" ghost={ghosts}"
    return line


def main():
    designs, lenses = trace.load()
    with ProcessPoolExecutor() as pool:
        lines = list(pool.map(work, [(c, designs[c[1]], n) for c in lenses for n in range(STOPS)], chunksize=4))
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(HEAD + "\n".join(lines) + "\n")
    print(f"{len(lenses)} lenses from {len({c[1] for c in lenses})} designs")


if __name__ == "__main__":
    main()
