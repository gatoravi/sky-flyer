#!/usr/bin/env python3
"""Top-down render of part of the Bay map using the firmware's exact texel lookup (for checking the look).
Usage: preview_topdown.py LAT LON SIZE_UNITS OUT.png"""
import sys, os, math
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_baymap as mb
d = np.load(os.path.join(mb.CACHE, "built.npz"))
code, otab, ot, tdata, jit, pal, toc = d["code"], d["otab"], d["ot"], d["tdata"], d["jit"], d["pal"], d["tile_of_code"]
lat, lon, size, out = float(sys.argv[1]), float(sys.argv[2]), float(sys.argv[3]), sys.argv[4]
cu, cv = mb.uv(lat, lon)
R = 512
img = np.zeros((R, R, 3), np.uint8)
KXF = int(mb.TU / 16 * 65536); KYF = int(mb.TV / 16 * 65536)
for y in range(R):
    v = cv + (R / 2 - y) / R * size
    for x in range(R):
        u = cu + (x - R / 2) / R * size
        FU, FV = int(u * 16), int(v * 16)
        bx, by = FU >> 6, FV >> 6
        t = otab[by, bx] if 0 <= by < otab.shape[0] and 0 <= bx < otab.shape[1] else 0
        idx = 255
        if t: idx = ot[t - 1][FV & 63, FU & 63]
        if idx == 255:
            j = jit[(FV & 31) * 32 + (FU & 31)] if jit.ndim == 1 else jit.ravel()[(FV & 31) * 32 + (FU & 31)]
            jx = (j & 15) - 16 if (j & 15) > 7 else (j & 15); jy = (j >> 4) - 16 if (j >> 4) > 7 else (j >> 4)
            cx = min(2047, max(0, ((FU + jx) * KXF) >> 16)); cy = min(2047, max(0, ((FV + jy) * KYF) >> 16))
            c = code[cy, cx]
            idx = c * 4 + tdata[toc[c]][FV & 31, FU & 31]
        img[y, x] = pal[idx]
Image.fromarray(img).save(out)
