#!/usr/bin/env python3
"""Build the Bay Area map pack for Sky Flyer (src/bay_map_data.h).

Inputs (downloaded once into tools/cache/ by fetch_data.sh):
  nlcd.png       USGS NLCD 2021 land cover, 2048x2048, EPSG:4326, bbox below (public domain)
  dem/*.png      Terrarium elevation tiles, zoom 11 (Mapzen / AWS Terrain Tiles; USGS 3DEP etc.)
  osm.json       OpenStreetMap freeways, trunk roads, bridges, runways (ODbL)
  osm_air.json   OpenStreetMap airport outlines, aprons, taxiways, terminals (ODbL)

World units: 1 unit = 0.1 mile across the ground and up (528 ft); the altimeter shows real feet.
u grows east, v grows north, (0, 0) = south-west corner of the box.

Output, all in one header:
  coarse map  2048x2048 bytes, one "code" per texel (land class x hill shade, or a flat class), zlib
  overlay     sparse 64x64 tiles at 16 texels/unit for airports and bridges (palette index, 255 = none), zlib
  palette     RGB per code x tone (4 tones per code), detail tiles that give each code fine texture
  runways, airports, 3-D landmarks (bridge towers, cables, skyscrapers) and a 64x64 minimap
"""
import json, math, os, sys, zlib, struct, collections
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
CACHE = os.path.join(HERE, "cache")
OUT_H = os.path.join(HERE, "..", "src", "bay_map_data.h")
PREVIEW = os.path.join(HERE, "..", "docs", "bay_map_preview.png")

LON0, LON1, LAT0, LAT1 = -123.2, -121.5, 36.98, 38.36
N = 2048
LATM = (LAT0 + LAT1) / 2
KX = math.cos(math.radians(LATM)) * 69.17 * 10   # units per degree of longitude
KY = 69.05 * 10                                   # units per degree of latitude
SPAN_U, SPAN_V = (LON1 - LON0) * KX, (LAT1 - LAT0) * KY
TU, TV = N / SPAN_U, N / SPAN_V                   # coarse texels per unit
FINE = 16                                         # overlay / detail texels per unit
BLK = 64                                          # overlay tile = 64x64 fine texels = 4x4 units

def uv(lat, lon): return ((lon - LON0) * KX, (lat - LAT0) * KY)
def cxy(lat, lon):  # coarse pixel, row 0 = south
    u, v = uv(lat, lon); return (u * TU, v * TV)

# ---------------------------------------------------------------- codes and colours
LAND = ["downtown", "city", "suburb", "park", "forest", "woodland", "shrub", "grass", "farm", "pasture"]
NSH = 4                                           # hill shade levels 0 (shadow) .. 3 (sunlit); 2 = flat
FLAT = ["water", "lake", "marsh", "sand", "road", "bridge", "airfield", "runway", "ggb", "rwyline",
        "apron", "roof", "taxiline", "baybridge", "salt"]
CODE = {}
for i, n in enumerate(LAND):
    for s in range(NSH): CODE[(n, s)] = i * NSH + s
for i, n in enumerate(FLAT): CODE[n] = len(LAND) * NSH + i
NCODE = len(LAND) * NSH + len(FLAT)
assert NCODE <= 64

# 4 tones per class: tone 0 = the main colour (also used far away), 1..3 = detail colours
TONES = {
    "downtown": [(150, 146, 150), (190, 186, 182), (96, 96, 104), (120, 132, 150)],
    "city":     [(176, 164, 150), (206, 196, 180), (110, 108, 112), (150, 120, 104)],
    "suburb":   [(170, 172, 140), (204, 190, 170), (118, 116, 116), (88, 140, 70)],
    "park":     [(104, 168, 80), (84, 146, 64), (60, 120, 52), (180, 176, 150)],
    "forest":   [(44, 104, 50), (30, 84, 40), (62, 126, 62), (24, 68, 32)],
    "woodland": [(122, 150, 84), (84, 122, 60), (168, 168, 104), (64, 104, 52)],
    "shrub":    [(150, 150, 96), (116, 126, 74), (178, 168, 114), (96, 106, 64)],
    "grass":    [(212, 192, 120), (196, 174, 104), (226, 208, 140), (150, 150, 86)],
    "farm":     [(176, 140, 84), (150, 118, 70), (128, 150, 74), (196, 168, 104)],
    "pasture":  [(178, 184, 92), (156, 164, 80), (198, 196, 112), (132, 150, 72)],
    "water":    [(42, 92, 168), (62, 118, 196), (36, 82, 154), (42, 92, 168)],
    "lake":     [(56, 122, 190), (80, 144, 206), (50, 110, 176), (56, 122, 190)],
    "marsh":    [(110, 140, 100), (80, 120, 96), (60, 110, 150), (140, 150, 100)],
    "sand":     [(220, 206, 164), (206, 192, 150), (232, 220, 182), (196, 184, 146)],
    "road":     [(96, 96, 100), (120, 120, 124), (96, 96, 100), (230, 210, 90)],
    "bridge":   [(150, 150, 156), (110, 110, 116), (190, 190, 196), (150, 150, 156)],
    "airfield": [(120, 168, 88), (104, 152, 76), (136, 180, 100), (120, 168, 88)],
    "runway":   [(66, 66, 72), (78, 78, 84), (58, 58, 64), (66, 66, 72)],
    "ggb":      [(196, 58, 40), (160, 44, 30), (220, 80, 56), (196, 58, 40)],
    "rwyline":  [(240, 240, 240)] * 4,
    "apron":    [(150, 150, 150), (140, 140, 142), (164, 164, 164), (150, 150, 150)],
    "roof":     [(196, 200, 206), (170, 176, 184), (220, 222, 226), (196, 200, 206)],
    "taxiline": [(232, 196, 60)] * 4,
    "baybridge":[(176, 180, 188), (130, 134, 140), (210, 212, 218), (176, 180, 188)],
    "salt":     [(196, 110, 96), (170, 96, 110), (120, 150, 120), (196, 110, 96)],
}
SHADE = [0.62, 0.82, 1.0, 1.14]

def code_rgb(code, tone):
    if code < len(LAND) * NSH:
        name, s = LAND[code // NSH], code % NSH
        r, g, b = TONES[name][tone]
        f = SHADE[s]
        return tuple(min(255, int(c * f)) for c in (r, g, b))
    return TONES[FLAT[code - len(LAND) * NSH]][tone]

# ---------------------------------------------------------------- land cover
def load_landcover():
    im = Image.open(os.path.join(CACHE, "nlcd.png"))
    assert im.size == (N, N) and im.mode == "P"
    pal = im.getpalette()
    idx = np.array(im)[::-1]                      # row 0 = south
    rgb2cls = {
        (255, 255, 255): "water", (71, 107, 160): "water",
        (221, 201, 201): "park", (216, 147, 130): "suburb", (237, 0, 0): "city", (170, 0, 0): "downtown",
        (178, 173, 163): "sand", (104, 170, 99): "woodland", (28, 99, 48): "forest", (181, 201, 142): "woodland",
        (204, 186, 124): "shrub", (226, 226, 193): "grass", (219, 216, 61): "pasture", (170, 112, 40): "farm",
        (186, 216, 234): "marsh", (112, 163, 186): "marsh",
    }
    names = np.empty(256, dtype=object)
    for k in range(256):
        names[k] = rgb2cls.get(tuple(pal[3 * k:3 * k + 3]), "grass")
    return names[idx]

# ---------------------------------------------------------------- elevation and hill shade
def load_dem():
    z = 11; n = 2 ** z
    lons = LON0 + (np.arange(N) + 0.5) / N * (LON1 - LON0)
    lats = LAT0 + (np.arange(N) + 0.5) / N * (LAT1 - LAT0)
    gx = (lons + 180) / 360 * n * 256
    r = np.radians(lats)
    gy = (1 - np.log(np.tan(r) + 1 / np.cos(r)) / np.pi) / 2 * n * 256
    tiles = {}
    def tile(x, y):
        if (x, y) not in tiles:
            p = os.path.join(CACHE, "dem", f"{x}_{y}.png")
            a = np.asarray(Image.open(p).convert("RGB")).astype(np.float32)
            tiles[(x, y)] = a[..., 0] * 256 + a[..., 1] + a[..., 2] / 256 - 32768
        return tiles[(x, y)]
    elev = np.zeros((N, N), np.float32)
    ix = gx.astype(int); iy = gy.astype(int)
    for row in range(N):
        ty, py = iy[row] // 256, iy[row] % 256
        for tx in np.unique(ix // 256):
            m = (ix // 256) == tx
            elev[row, m] = tile(tx, ty)[py, ix[m] % 256]
    return elev                                    # metres, row 0 = south

def hillshade(elev):
    px_m = (SPAN_U / N) * 160.9                   # metres per texel (east-west)
    py_m = (SPAN_V / N) * 160.9
    e = np.clip(elev, -50, 1500)
    e = sum(np.roll(np.roll(e, dy, 0), dx, 1) for dy in (-1, 0, 1) for dx in (-1, 0, 1)) / 9.0
    dzdx = np.gradient(e, axis=1) / px_m
    dzdy = np.gradient(e, axis=0) / py_m          # +y = north
    ex = 2.0                                      # exaggerate the relief a bit
    nx, ny, nz = -dzdx * ex, -dzdy * ex, np.ones_like(e)
    l = np.sqrt(nx * nx + ny * ny + nz * nz)
    sun = np.array([-1.0, 1.0, 1.2]); sun /= np.linalg.norm(sun)   # from the north-west, 40 deg up
    lit = (nx * sun[0] + ny * sun[1] + nz * sun[2]) / l
    flat = sun[2]
    s = np.full(e.shape, 2, np.uint8)
    s[lit < flat - 0.06] = 1
    s[lit < flat - 0.22] = 0
    s[lit > flat + 0.07] = 3
    return s

# ---------------------------------------------------------------- OSM helpers
def osm(name):
    return json.load(open(os.path.join(CACHE, name)))["elements"]

def way_px(e):
    """Points of an OSM way in coarse map pixels (x = u*TU, y = v*TV; row 0 = south)."""
    return [cxy(p["lat"], p["lon"]) for p in e["geometry"]]

def merge_runways(elements):
    """OSM splits runways into several ways; merge them by ref into one centre line per runway."""
    segs = collections.defaultdict(list)
    for e in elements:
        t = e["tags"]
        if t.get("aeroway") != "runway": continue
        pts = [uv(p["lat"], p["lon"]) for p in e["geometry"]]
        if len(pts) < 2: continue
        w = t.get("width")
        try: w = float(str(w).split()[0])
        except (TypeError, ValueError): w = None
        surf = t.get("surface", "")
        segs[t.get("ref") or f"x{e['id']}"].append((pts, w, surf))
    rwys = []
    for ref, parts in segs.items():
        # group parts that are close together (the same ref exists at many airports)
        groups = []
        for pts, w, s in parts:
            for g in groups:
                if min(math.dist(a, b) for a in pts for b in g["pts"]) < 2.0:
                    g["pts"] += pts; g["w"] = g["w"] or w; break
            else:
                groups.append({"pts": list(pts), "w": w, "s": s})
        for g in groups:
            P = g["pts"]
            a, b = max(((p, q) for p in P for q in P), key=lambda pq: math.dist(*pq))
            length = math.dist(a, b)
            if length < 3.0: continue              # under ~500 m: skip strips and helipads
            if g["s"] in ("grass", "dirt", "gravel", "unpaved"): continue
            w = g["w"] or 30.0
            rwys.append({"ref": ref, "a": a, "b": b, "w": max(18.0, min(61.0, w)) / 160.9})
    return rwys

# ---------------------------------------------------------------- build the coarse map
def build_coarse():
    cls = load_landcover()
    print("land cover", collections.Counter(cls.ravel()).most_common(6))
    elev = load_dem()
    print("elevation range", elev.min(), elev.max())
    shade = hillshade(elev)

    # lakes: water not connected to the open water at the map's west edge
    water = (cls == "water")
    mask = Image.fromarray((water * 255).astype(np.uint8))
    ImageDraw.floodfill(mask, (2, N // 2), 128)
    sea = np.asarray(mask) == 128
    lake = water & ~sea
    # South Bay salt ponds: open water that NLCD calls barren/wetland near Alviso/Newark keep their colour

    code = np.zeros((N, N), np.uint8)
    for i, n in enumerate(LAND):
        m = cls == n
        code[m] = (i * NSH + shade[m]).astype(np.uint8)
    for n in ("marsh", "sand"):
        code[cls == n] = CODE[n]
    code[sea] = CODE["water"]
    code[lake] = CODE["lake"]

    # freeways and bridges: draw into a mask image, then apply (bridges only over water)
    road = Image.new("L", (N, N), 0)
    dr = ImageDraw.Draw(road)
    bridges = []
    for e in osm("osm.json"):
        t = e["tags"]
        if t.get("aeroway"): continue
        pts = way_px(e)
        isbridge = t.get("bridge") == "yes"
        if t.get("highway") in ("motorway", "trunk"):
            dr.line(pts, fill=1, width=1)
        if isbridge:
            bridges.append(e)
    rm = np.asarray(road)[::1]
    # PIL draws with row 0 at the top; our pixel y is v*TV with row 0 = south, so the arrays line up
    # as long as everything is drawn in (u*TU, v*TV) and read back as [row=v, col=u].
    land = ~(sea | lake)
    code[(rm == 1) & land] = CODE["road"]
    code[(rm == 1) & ~land] = CODE["bridge"]

    # airports: grass outline, then runways
    air = Image.new("L", (N, N), 0)
    da = ImageDraw.Draw(air)
    for e in osm("osm_air.json"):
        t = e["tags"]
        if t.get("aeroway") == "aerodrome" and e["type"] == "way" and len(e["geometry"]) > 2:
            da.polygon(way_px(e), fill=1)
    am = np.asarray(air) == 1
    code[am & land] = CODE["airfield"]
    rwys = merge_runways(osm("osm.json"))
    rw = Image.new("L", (N, N), 0)
    drw = ImageDraw.Draw(rw)
    for r in rwys:
        drw.line([(r["a"][0] * TU, r["a"][1] * TV), (r["b"][0] * TU, r["b"][1] * TV)], fill=1, width=1)
    code[np.asarray(rw) == 1] = CODE["runway"]
    return code, elev, rwys, bridges

# ---------------------------------------------------------------- overlay tiles (16 texels per unit)
class Overlay:
    def __init__(self):
        self.tiles = {}                            # (bx, by) -> 64x64 uint8 array, 255 = transparent

    def canvas(self, u0, v0, u1, v1):
        bx0, by0 = int(u0 * FINE) // BLK, int(v0 * FINE) // BLK
        bx1, by1 = int(u1 * FINE) // BLK + 1, int(v1 * FINE) // BLK + 1
        w, h = (bx1 - bx0) * BLK, (by1 - by0) * BLK
        im = Image.new("L", (w, h), 255)
        return im, ImageDraw.Draw(im), (bx0 * BLK, by0 * BLK, bx0, by0)

    def P(self, org, u, v):
        return (u * FINE - org[0], v * FINE - org[1])

    def commit(self, im, org):
        a = np.asarray(im)
        bx0, by0 = org[2], org[3]
        for j in range(a.shape[0] // BLK):
            for i in range(a.shape[1] // BLK):
                t = a[j * BLK:(j + 1) * BLK, i * BLK:(i + 1) * BLK]
                if (t == 255).all(): continue
                k = (bx0 + i, by0 + j)
                if k in self.tiles:
                    old = self.tiles[k]
                    self.tiles[k] = np.where(t == 255, old, t)
                else:
                    self.tiles[k] = t.copy()

def pidx(name, tone=0): return CODE[name] * 4 + tone

def draw_runway(dr, org, ov, a, b, w, markings=True):
    (ua, va), (ub, vb) = a, b
    L = math.dist(a, b); dx, dy = (ub - ua) / L, (vb - va) / L; nx, ny = -dy, dx
    hw = w / 2
    def quad(s0, s1, o0, o1, fill):
        pts = [(ua + dx * s + nx * o, va + dy * s + ny * o) for s, o in ((s0, o0), (s1, o0), (s1, o1), (s0, o1))]
        dr.polygon([ov.P(org, u, v) for u, v in pts], fill=fill)
    quad(0, L, -hw, hw, pidx("runway"))
    if not markings: return
    t = 1.2 / FINE                                 # ~1 texel wide stripes
    s = 0.0
    while s < L:                                   # dashed centre line
        if 0.6 < s < L - 0.6: quad(s, min(L, s + 0.18), -t / 2, t / 2, pidx("rwyline"))
        s += 0.36
    for end in (0, 1):                             # piano-key threshold bars at both ends
        s0 = 0.06 if end == 0 else L - 0.06 - 0.25
        n = 6
        for k in range(n):
            o = -hw + hw * 2 * (k + 0.5) / n
            if abs(o) < hw * 0.2: continue
            quad(s0, s0 + 0.25, o - t * 0.6, o + t * 0.6, pidx("rwyline"))
        # touchdown zone blocks
        s1 = 0.45 if end == 0 else L - 0.45 - 0.2
        for o in (-hw * 0.55, hw * 0.55):
            quad(s1, s1 + 0.2, o - t, o + t, pidx("rwyline"))

def build_overlay(rwys):
    ov = Overlay()
    air = osm("osm_air.json")
    big = {"SFO", "OAK", "SJC", "NUQ", "PAO", "SQL", "HWD", "HAF", "LVK", "CCR", "RHV", "APC", "NOT", "SUU"}
    airports = []
    for e in air:
        t = e["tags"]
        if t.get("aeroway") != "aerodrome" or e["type"] != "way": continue
        code = t.get("iata")
        pts = [uv(p["lat"], p["lon"]) for p in e["geometry"]]
        us, vs = [p[0] for p in pts], [p[1] for p in pts]
        box = (min(us), min(vs), max(us), max(vs))
        inside = [r for r in rwys if box[0] - 0.5 < r["a"][0] < box[2] + 0.5 and box[1] - 0.5 < r["a"][1] < box[3] + 0.5]
        if not inside: continue
        name = t.get("name", "").replace(" International Airport", "").replace(" Airport", "").replace(" Municipal", "")
        airports.append({"code": code or "", "name": name, "u": (box[0] + box[2]) / 2, "v": (box[1] + box[3]) / 2,
                         "box": box, "rwys": inside})
        if code not in big or code == "SUU": continue
        im, dr, org = ov.canvas(box[0] - 0.3, box[1] - 0.3, box[2] + 0.3, box[3] + 0.3)
        dr.polygon([ov.P(org, u, v) for u, v in pts], fill=pidx("airfield"))
        # aprons, then taxiways, then buildings, then runways on top
        def inbox(e2):
            g = e2["geometry"][0]; u, v = uv(g["lat"], g["lon"])
            return box[0] - 0.2 < u < box[2] + 0.2 and box[1] - 0.2 < v < box[3] + 0.2
        for e2 in air:
            if e2["tags"].get("aeroway") == "apron" and e2["type"] == "way" and inbox(e2):
                dr.polygon([ov.P(org, *uv(p["lat"], p["lon"])) for p in e2["geometry"]], fill=pidx("apron"))
        for e2 in air:
            if e2["tags"].get("aeroway") == "taxiway" and inbox(e2):
                P = [ov.P(org, *uv(p["lat"], p["lon"])) for p in e2["geometry"]]
                dr.line(P, fill=pidx("apron", 1), width=3 if code in ("SFO", "OAK", "SJC") else 2)
        for e2 in air:
            if e2["tags"].get("aeroway") == "taxiway" and inbox(e2) and code in ("SFO", "OAK", "SJC"):
                P = [ov.P(org, *uv(p["lat"], p["lon"])) for p in e2["geometry"]]
                dr.line(P, fill=pidx("taxiline"), width=1)
        for e2 in air:
            if e2["tags"].get("aeroway") in ("terminal", "hangar") and e2["type"] == "way" and inbox(e2):
                dr.polygon([ov.P(org, *uv(p["lat"], p["lon"])) for p in e2["geometry"]],
                           fill=pidx("roof", 0 if e2["tags"]["aeroway"] == "terminal" else 1))
        for r in inside:
            draw_runway(dr, org, ov, r["a"], r["b"], r["w"])
        ov.commit(im, org)
    print("airports", [(a["code"], a["name"], len(a["rwys"])) for a in airports])
    return ov, airports

BRIDGE_LINES = collections.defaultdict(list)

def clear_bridge_corridor(code, pts):
    """NLCD counts bridge decks as built-up land. Along a bridge, a thin strip of non-water with water a few
    texels away on both sides becomes water (the overlay draws the real deck); islands like Yerba Buena stay."""
    wet = (CODE["water"], CODE["lake"])
    for _ in range(2):
        for (u0, v0), (u1, v1) in zip(pts, pts[1:]):
            x0, y0, x1, y1 = u0 * TU, v0 * TV, u1 * TU, v1 * TV
            L = math.hypot(x1 - x0, y1 - y0)
            if L < 1e-6: continue
            nx, ny = -(y1 - y0) / L, (x1 - x0) / L
            for k in range(int(L * 4) + 1):
                t = k / (L * 4) if L > 0 else 0
                px, py = x0 + (x1 - x0) * t, y0 + (y1 - y0) * t
                for o in range(-6, 7):
                    qx, qy = int(px + nx * o), int(py + ny * o)
                    if not (0 <= qx < N and 0 <= qy < N) or code[qy, qx] in wet: continue
                    if code[qy, qx] == CODE["marsh"]:            # mixed shore pixels along the deck
                        code[qy, qx] = CODE["water"]; continue
                    if abs(o) > 2: continue
                    def w(d):
                        ax, ay = int(px + nx * d), int(py + ny * d)
                        return 0 <= ax < N and 0 <= ay < N and code[ay, ax] in wet
                    if (w(4) or w(5)) and (w(-4) or w(-5)):
                        code[qy, qx] = CODE["water"]

def snap_to(lines, u, v):
    best, bp = 1e9, (u, v)
    for pts in lines:
        for (u0, v0), (u1, v1) in zip(pts, pts[1:]):
            dx, dy = u1 - u0, v1 - v0
            L2 = dx * dx + dy * dy or 1e-9
            t = max(0, min(1, ((u - u0) * dx + (v - v0) * dy) / L2))
            pu, pv = u0 + dx * t, v0 + dy * t
            d = math.hypot(pu - u, pv - v)
            if d < best: best, bp = d, (pu, pv)
    return bp, best

def bridge_lines_for(name):
    key = "Golden Gate" if name.startswith("Golden Gate") else "Oakland Bay" if name.startswith("Bay Bridge") else None
    if not key: return None
    return [p for n, L in BRIDGE_LINES.items() if key in n for p in L]

def build_bridge_overlay(ov, bridges, code):
    """Bridges over the water at 16 texels/unit (Golden Gate in orange, Bay Bridge silver)."""
    named = collections.Counter()
    for e in bridges:
        t = e["tags"]
        name = t.get("bridge:name") or t.get("name") or ""
        pts = [uv(p["lat"], p["lon"]) for p in e["geometry"]]
        L = sum(math.dist(pts[i], pts[i + 1]) for i in range(len(pts) - 1))
        if L < 1.0: continue
        # only bridges that are mostly over water in the coarse map
        wet = tot = 0
        for (u0, v0), (u1, v1) in zip(pts, pts[1:]):        # sample along the deck, not just at its nodes
            n = max(1, int(math.dist((u0, v0), (u1, v1)) / 0.3))
            for k in range(n + 1):
                u, v = u0 + (u1 - u0) * k / n, v0 + (v1 - v0) * k / n
                c = code[min(N - 1, int(v * TV)), min(N - 1, int(u * TU))]
                wet += c in (CODE["water"], CODE["lake"], CODE["bridge"], CODE["marsh"]); tot += 1
        if wet < tot * 0.35: continue
        named[name] += 1
        BRIDGE_LINES[name].append(pts)
        clear_bridge_corridor(code, pts)
        us, vs = [p[0] for p in pts], [p[1] for p in pts]
        im, dr, org = ov.canvas(min(us) - 0.3, min(vs) - 0.3, max(us) + 0.3, max(vs) + 0.3)
        deck = "ggb" if "Golden Gate" in name else "baybridge" if "Oakland Bay" in name else "bridge"
        P = [ov.P(org, u, v) for u, v in pts]
        hw = int(t.get("lanes", "3")) if str(t.get("lanes", "3")).isdigit() else 3
        dr.line(P, fill=pidx(deck, 1), width=max(3, min(5, hw + 1)))
        dr.line(P, fill=pidx(deck, 0), width=max(2, min(4, hw)))
        ov.commit(im, org)
    print("bridges drawn", named.most_common())

# ---------------------------------------------------------------- 3-D landmarks
# kind: 0 box, 1 box + spire, 2 pyramid, 3 tower pair (bridge tower: two legs + cross beams), 4 thin mast
# h in units (1 unit = 1,000 ft); s = half-width in units (1 unit = 0.1 mile = 528 ft)
FT_PER_UNIT = 528.0                      # heights use the same unit as the ground (0.1 mile), so towers look right
DECK_FT = 215.0                           # Golden Gate / Bay Bridge decks, roughly
def ft(x): return x / FT_PER_UNIT
def m(x): return x / 160.9
LANDMARKS = [
    # name, lat, lon, half-width (units), height (units), rgb, kind
    ("Golden Gate S tower", 37.81176, -122.47774, m(16), ft(746), (196, 58, 40), 3),
    ("Golden Gate N tower", 37.82511, -122.47905, m(16), ft(746), (196, 58, 40), 3),
    ("Bay Bridge W1", 37.79143, -122.38493, m(12), ft(526), (176, 180, 188), 3),
    ("Bay Bridge W2", 37.79620, -122.37962, m(12), ft(526), (176, 180, 188), 3),
    ("Bay Bridge W3", 37.80256, -122.37253, m(12), ft(526), (176, 180, 188), 3),
    ("Bay Bridge W4", 37.80733, -122.36722, m(12), ft(526), (176, 180, 188), 3),
    ("Bay Bridge E tower", 37.81527, -122.35603, m(14), ft(525), (232, 232, 232), 4),
    ("Salesforce Tower", 37.78970, -122.39690, m(26), ft(1070), (186, 196, 206), 0),
    ("Transamerica Pyramid", 37.79520, -122.40280, m(26), ft(853), (236, 236, 232), 2),
    ("181 Fremont", 37.78960, -122.39560, m(18), ft(802), (120, 140, 160), 1),
    ("555 California", 37.79210, -122.40360, m(24), ft(779), (96, 70, 70), 0),
    ("Millennium Tower", 37.79070, -122.39640, m(20), ft(645), (170, 190, 200), 0),
    ("Park Tower", 37.79110, -122.39350, m(22), ft(605), (140, 150, 140), 0),
    ("One Rincon Hill", 37.78680, -122.39250, m(18), ft(641), (190, 200, 210), 0),
    ("Coit Tower", 37.80240, -122.40580, m(6), ft(210 + 280), (240, 232, 214), 0),
    ("Sutro Tower", 37.75520, -122.45280, m(10), ft(977 + 834), (200, 40, 40), 4),
    ("Hoover Tower", 37.42760, -122.16670, m(10), ft(285), (220, 196, 150), 1),
    ("Alcatraz lighthouse", 37.82640, -122.42280, m(6), ft(84 + 60), (236, 236, 232), 0),
    ("Alcatraz cellhouse", 37.82680, -122.42200, m(40), ft(70), (210, 200, 180), 0),
    ("Oakland Tribune", 37.80460, -122.27140, m(8), ft(305), (196, 120, 100), 1),
    ("Point Reyes Lighthouse", 37.99560, -123.02320, m(5), ft(60), (240, 240, 240), 0),
    ("Levi's Stadium", 37.40320, -121.96940, m(70), ft(200), (196, 40, 40), 0),
    ("Oracle Park", 37.77860, -122.38930, m(60), ft(110), (90, 96, 104), 0),
    ("SFO tower", 37.61640, -122.38420, m(10), ft(221), (220, 224, 230), 1),
]
# skyscraper clusters: (lat, lon, radius in units, count, min/max height in ft, seed)
CLUSTERS = [
    (37.7900, -122.3990, 2.6, 26, 250, 600, 1),   # SF Financial District and SoMa
    (37.7840, -122.4100, 2.0, 8, 150, 350, 2),    # Union Square / Tenderloin
    (37.8040, -122.2700, 2.2, 10, 200, 420, 3),   # downtown Oakland
    (37.3350, -121.8900, 2.4, 9, 150, 300, 4),    # downtown San Jose (height limits from SJC)
    (37.8710, -122.2730, 1.2, 3, 120, 180, 5),    # Berkeley
    (37.5630, -122.3240, 1.0, 3, 120, 200, 6),    # San Mateo
]
CABLES = [  # suspension cables: list of (lat, lon, height ft) points, drawn as a sagging line
    ("Golden Gate", [(37.80820, -122.47740, 240), (37.81176, -122.47774, 746), (37.82511, -122.47905, 746),
                     (37.82990, -122.47960, 240)], (196, 58, 40)),
    ("Bay Bridge W", [(37.78860, -122.38810, 200), (37.79143, -122.38493, 526), (37.79620, -122.37962, 526),
                      (37.79940, -122.37608, 280), (37.80256, -122.37253, 526), (37.80733, -122.36722, 526),
                      (37.81030, -122.36390, 220)], (176, 180, 188)),
    ("Bay Bridge E", [(37.81380, -122.35820, 200), (37.81527, -122.35603, 525), (37.81710, -122.35330, 200)],
     (232, 232, 232)),
]

def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)

def build_landmarks(code):
    out = []
    for name, lat, lon, s, h, c, kind in LANDMARKS:
        u, v = uv(lat, lon)
        lines = bridge_lines_for(name)
        if lines:
            (u, v), d = snap_to(lines, u, v)
            print(f"  snapped {name} by {d * 160.9:.0f} m")
        out.append((u, v, s, h, rgb565(c), kind, name))
    rng = np.random.RandomState(42)
    greys = [(140, 140, 136), (110, 112, 118), (164, 160, 150), (124, 136, 150), (150, 146, 136), (96, 104, 112), (176, 170, 160)]
    for lat, lon, rad, cnt, h0, h1, seed in CLUSTERS:
        rng = np.random.RandomState(seed)
        cu, cv = uv(lat, lon)
        placed = 0
        for _ in range(cnt * 40):
            if placed >= cnt: break
            a, r = rng.uniform(0, 2 * math.pi), rad * math.sqrt(rng.uniform(0, 1))
            u, v = cu + r * math.cos(a), cv + r * math.sin(a)
            cc = code[int(v * TV), int(u * TU)]
            if cc >= len(LAND) * NSH or LAND[cc // NSH] not in ("downtown", "city"): continue
            s = m(rng.uniform(14, 24))
            if any(abs(o[0] - u) < o[2] + s + 0.12 and abs(o[1] - v) < o[2] + s + 0.12 for o in out): continue
            hh = ft(rng.uniform(h0, h1) * (1.0 - 0.5 * r / rad))
            out.append((u, v, s, hh, rgb565(greys[rng.randint(len(greys))]), 0, ""))
            placed += 1
    cables = []
    for name, pts, c in CABLES:
        lines = bridge_lines_for(name)
        P = []
        for la, lo, hf in pts:
            u, v = uv(la, lo)
            if lines: (u, v), _ = snap_to(lines, u, v)
            P.append((u, v, ft(hf)))
        cables.append((P, rgb565(c)))
    return out, cables

# ---------------------------------------------------------------- detail tiles (32x32 per land class)
def detail_tiles():
    rng = np.random.RandomState(7)
    T = 32
    tiles = {}
    def noise(scale, seed):
        r = np.random.RandomState(seed)
        g = r.rand(T // scale + 1, T // scale + 1)
        im = Image.fromarray((g * 255).astype(np.uint8)).resize((T + scale, T + scale), Image.BICUBIC)
        return np.asarray(im)[:T, :T] / 255.0
    def blocks(street, gap, p_dark, p_tree, seed):
        r = np.random.RandomState(seed)
        t = np.zeros((T, T), np.uint8)
        for by in range(0, T, gap):
            for bx in range(0, T, gap):
                tone = 1 if r.rand() < 0.55 else 0
                if r.rand() < p_dark: tone = 3
                t[by:by + gap, bx:bx + gap] = tone
                if p_tree and r.rand() < p_tree:
                    yy, xx = by + r.randint(gap), bx + r.randint(gap)
                    t[yy % T, xx % T] = 3
        for k in range(0, T, gap):
            t[k:k + street, :] = 2; t[:, k:k + street] = 2
        return t
    tiles["downtown"] = blocks(1, 8, 0.25, 0, 1)
    sub = blocks(1, 8, 0.0, 0, 2)
    tiles["city"] = sub
    # suburb: houses (1) in lawns (0), streets (2), trees (3)
    t = np.zeros((T, T), np.uint8)
    for by in range(0, T, 8):
        for bx in range(0, T, 4):
            t[by + 2:by + 4, bx + 1:bx + 3] = 1
            t[by + 5:by + 7, bx + 1:bx + 3] = 1
    for k in range(0, T, 8): t[k, :] = 2
    tn = noise(4, 3); t[(tn > 0.72) & (t == 0)] = 3
    tiles["suburb"] = t
    def speckle(seed, a, b, c):
        n1, n2 = noise(8, seed), rng.rand(T, T)
        t = np.zeros((T, T), np.uint8)
        t[n1 < a] = 1; t[n2 < b] = 3; t[(n1 > c)] = 2
        return t
    tiles["park"] = speckle(11, 0.35, 0.08, 0.85)
    tiles["forest"] = speckle(12, 0.4, 0.2, 0.75)
    tiles["woodland"] = speckle(13, 0.3, 0.12, 0.8)
    tiles["shrub"] = speckle(14, 0.4, 0.1, 0.8)
    tiles["grass"] = speckle(15, 0.3, 0.05, 0.8)
    t = np.zeros((T, T), np.uint8)              # farm: field stripes
    for x in range(T): t[:, x] = (x // 4) % 2
    t[16:, :] = np.where(t[16:, :] == 1, 3, 0)
    t[:, ::16] = 2
    tiles["farm"] = t
    t = np.zeros((T, T), np.uint8); t[rng.rand(T, T) < 0.15] = 1; t[rng.rand(T, T) < 0.05] = 3
    tiles["pasture"] = t
    w = np.zeros((T, T), np.uint8); w[rng.rand(T, T) < 0.035] = 1
    tiles["water"] = w; tiles["lake"] = w
    t = speckle(16, 0.3, 0.0, 0.85); t[noise(4, 17) > 0.8] = 2
    tiles["marsh"] = t
    tiles["sand"] = speckle(18, 0.25, 0.05, 0.85)
    t = np.zeros((T, T), np.uint8); t[::6, :] = 1
    tiles["road"] = t
    for n in FLAT:
        tiles.setdefault(n, np.zeros((T, T), np.uint8))
    return tiles

def jitter_table():
    """Smooth offsets (in fine texels, -4..3) that roughen the edges between coarse texels."""
    def smooth(seed):
        r = np.random.RandomState(seed)
        g = r.rand(5, 5)
        g[4, :] = g[0, :]; g[:, 4] = g[:, 0]          # wrap
        im = Image.fromarray((g * 255).astype(np.uint8)).resize((40, 40), Image.BICUBIC)
        a = np.asarray(im)[4:36, 4:36] / 255.0
        a = a + np.random.RandomState(seed + 9).rand(32, 32) * 0.35
        a = (a - a.min()) / (a.max() - a.min())
        return np.clip((a * 8).astype(int) - 4, -4, 3)
    jx, jy = smooth(21), smooth(22)
    return ((jx & 15) | ((jy & 15) << 4)).astype(np.uint8)

# ---------------------------------------------------------------- compression
def rle(a):
    """Byte RLE: value, then run length as 1 byte (1..255) or 0 + uint16 little endian for long runs."""
    a = a.ravel()
    out = bytearray()
    i, n = 0, len(a)
    # run starts: indices where the value changes
    change = np.flatnonzero(np.diff(a)) + 1
    starts = np.concatenate(([0], change)); ends = np.concatenate((change, [n]))
    for s, e in zip(starts, ends):
        v = int(a[s]); L = int(e - s)
        while L > 0:
            k = min(L, 65535)
            if k < 256: out += bytes((v, k))
            else: out += bytes((v, 0)) + struct.pack("<H", k)
            L -= k
    return bytes(out)

def c_bytes(name, data, per=24):
    lines = [f"static const uint8_t {name}[{len(data)}] PROGMEM = {{"]
    for i in range(0, len(data), per):
        lines.append("  " + ",".join(str(b) for b in data[i:i + per]) + ",")
    lines.append("};")
    return "\n".join(lines)

# ---------------------------------------------------------------- minimap + preview
def minimap(code, size=64):
    rgb = np.zeros((N, N, 3), np.uint8)
    lut = np.array([code_rgb(c, 0) for c in range(NCODE)] + [(0, 0, 0)] * (256 - NCODE), np.uint8)
    rgb = lut[code]
    im = Image.fromarray(rgb[::-1])                # north up for viewing
    small = im.resize((size, size), Image.BOX)
    return im, small

def main():
    code, elev, rwys, bridges = build_coarse()
    ov, airports = build_overlay(rwys)
    build_bridge_overlay(ov, bridges, code)
    marks, cables = build_landmarks(code)
    tiles = detail_tiles()
    jit = jitter_table()

    full, small = minimap(code)
    os.makedirs(os.path.dirname(PREVIEW), exist_ok=True)
    full.resize((1024, 1024), Image.BOX).save(PREVIEW)
    small.resize((256, 256), Image.NEAREST).save(PREVIEW.replace(".png", "_mini.png"))

    coarse_rle = zlib.compress(code.tobytes(), 9)
    print("coarse map zlib", len(coarse_rle))
    keys = sorted(ov.tiles, key=lambda k: (k[1], k[0]))
    otab = np.zeros((int(SPAN_V * FINE) // BLK + 1, int(SPAN_U * FINE) // BLK + 1), np.uint16)
    for i, k in enumerate(keys): otab[k[1], k[0]] = i + 1
    ot = np.stack([ov.tiles[k] for k in keys]) if keys else np.zeros((0, BLK, BLK), np.uint8)
    ov_rle = zlib.compress(ot.tobytes(), 9)
    print("overlay tiles", len(keys), "raw", ot.size, "zlib", len(ov_rle))

    # palette: NCODE*4 entries of RGB
    pal = []
    for c in range(64):
        for t in range(4):
            pal.append(code_rgb(c, t) if c < NCODE else (255, 0, 255))
    tile_names = LAND + FLAT
    tile_of_code = [tile_names.index(LAND[c // NSH]) if c < len(LAND) * NSH else tile_names.index(FLAT[c - len(LAND) * NSH])
                    for c in range(NCODE)]
    tdata = np.stack([tiles[n] for n in tile_names]).astype(np.uint8)

    # minimap 64x64 RGB565 (row 0 = north)
    mm = np.asarray(small).astype(np.uint16)
    mm565 = ((mm[..., 0] & 0xF8) << 8) | ((mm[..., 1] & 0xFC) << 3) | (mm[..., 2] >> 3)

    # home airports to show on the compass / minimap and use for landing checks
    H = []
    H.append("// Generated by tools/make_baymap.py: do not edit. Map data: USGS NLCD 2021 (public domain),")
    H.append("// OpenStreetMap contributors (ODbL), Terrain Tiles (Mapzen/AWS: USGS 3DEP and others).")
    H.append("#pragma once")
    H.append("#include <stdint.h>")
    H.append(f"#define BAY_N {N}")
    H.append(f"#define BAY_SPAN_U {SPAN_U:.4f}f")
    H.append(f"#define BAY_SPAN_V {SPAN_V:.4f}f")
    H.append(f"#define BAY_OBW {otab.shape[1]}")
    H.append(f"#define BAY_OBH {otab.shape[0]}")
    H.append(f"#define BAY_NTILES {len(keys)}")
    H.append(f"#define BAY_NCODE {NCODE}")
    H.append(f"#define BAY_FT_PER_UNIT {FT_PER_UNIT:.1f}f")
    H.append(f"#define BAY_DECK_H {ft(DECK_FT):.4f}f")
    H.append(f"#define BAY_CODE_WATER {CODE['water']}")
    H.append(f"#define BAY_CODE_LAKE {CODE['lake']}")
    H.append(f"#define BAY_CODE_MARSH {CODE['marsh']}")
    H.append(f"#define BAY_CODE_AIRFIELD {CODE['airfield']}")
    H.append(f"#define BAY_CODE_RUNWAY {CODE['runway']}")
    H.append(f"#define BAY_CODE_RWYLINE {CODE['rwyline']}")
    H.append(f"#define BAY_CODE_APRON {CODE['apron']}")
    H.append(f"#define BAY_CODE_TAXILINE {CODE['taxiline']}")
    H.append(f"#define BAY_CODE_ROOF {CODE['roof']}")
    H.append(c_bytes("bay_coarse_z", coarse_rle))
    H.append(c_bytes("bay_overlay_z", ov_rle))
    nz = [(int(j), int(i), int(otab[j, i])) for j, i in zip(*np.nonzero(otab))]
    H.append(f"struct BayTileRef {{ uint16_t bx, by, id; }};")
    H.append(f"static const BayTileRef bay_tile_refs[{max(1, len(nz))}] = {{" + ",".join(f"{{{i},{j},{t}}}" for j, i, t in nz) + "};")
    H.append(f"static const uint8_t bay_pal[256][3] = {{" + ",".join("{%d,%d,%d}" % p for p in pal) + "};")
    H.append(f"static const uint8_t bay_tile_of_code[{NCODE}] = {{" + ",".join(map(str, tile_of_code)) + "};")
    H.append(c_bytes(f"bay_detail", tdata.tobytes()))
    H.append(c_bytes("bay_jitter", jit.tobytes()))
    H.append(f"static const uint16_t bay_minimap[64*64] PROGMEM = {{" + ",".join(str(int(x)) for x in mm565.ravel()) + "};")
    H.append("struct BayRunway { float u0, v0, u1, v1, hw; };")
    H.append("struct BayAirport { const char *code, *name; float u, v; uint8_t r0, nr; };")
    rlist, alist = [], []
    for a in airports:
        r0 = len(rlist)
        for r in a["rwys"]:
            rlist.append("{%.3ff,%.3ff,%.3ff,%.3ff,%.4ff}" % (r["a"][0], r["a"][1], r["b"][0], r["b"][1], r["w"] / 2))
        alist.append('{"%s","%s",%.3ff,%.3ff,%d,%d}' % (a["code"], a["name"].replace('"', ''), a["u"], a["v"], r0, len(a["rwys"])))
    H.append(f"static const BayRunway bay_runways[{len(rlist)}] = {{" + ",".join(rlist) + "};")
    H.append(f"static const BayAirport bay_airports[{len(alist)}] = {{" + ",".join(alist) + "};")
    H.append(f"#define BAY_NRWY {len(rlist)}")
    H.append(f"#define BAY_NAIRPORT {len(alist)}")
    H.append("struct BayMark { float u, v, s, h; uint16_t c; uint8_t kind; };")
    H.append(f"static const BayMark bay_marks[{len(marks)}] = {{" +
             ",".join("{%.3ff,%.3ff,%.4ff,%.4ff,0x%04X,%d}" % (u, v, s, h, c, k) for u, v, s, h, c, k, _ in marks) + "};")
    H.append(f"#define BAY_NMARK {len(marks)}")
    cp, ci = [], []
    for pts, c in cables:
        ci.append("{%d,%d,0x%04X}" % (len(cp), len(pts), c))
        for u, v, h in pts: cp.append("{%.3ff,%.3ff,%.4ff}" % (u, v, h))
    H.append("struct BayCablePt { float u, v, h; };")
    H.append("struct BayCable { uint8_t p0, n; uint16_t c; };")
    H.append(f"static const BayCablePt bay_cable_pts[{len(cp)}] = {{" + ",".join(cp) + "};")
    H.append(f"static const BayCable bay_cables[{len(ci)}] = {{" + ",".join(ci) + "};")
    H.append(f"#define BAY_NCABLE {len(ci)}")
    # where to start: SFO runway 28R, east end, heading west-north-west
    sfo = [a for a in airports if a["code"] == "SFO"][0]
    best = None
    for i, r in enumerate(rlist):
        pass
    H.append("")
    np.savez_compressed(os.path.join(CACHE, "built.npz"), code=code, otab=otab, ot=ot, tdata=tdata,
                        jit=jit, pal=np.array(pal, np.uint8), tile_of_code=np.array(tile_of_code))
    os.makedirs(os.path.dirname(OUT_H), exist_ok=True)
    open(OUT_H, "w").write("\n".join(H) + "\n")
    print("wrote", OUT_H, os.path.getsize(OUT_H), "bytes;", len(marks), "landmarks;", len(rlist), "runways")

if __name__ == "__main__":
    main()
