#!/usr/bin/env python3
"""Models a chess set with Forma, and writes the chess scene.

    tools/chess/make_chess.py [--out DIR] [--scripts DIR] [--previews] [--scene FILE] [NAME...]

Forma (https://github.com/wrong-nebula/forma, GPL-3.0) is a small headless
modelling engine driven by a text language, Forma-Pipe: `box(...) | cut(...)`.
This script computes the curves (the pieces' lathe profiles, the knight's
outline) and writes one Forma-Pipe script per model; Forma does the modelling
(revolving, booleans, lofts, bevels, text) and writes a GLB. Forma's materials
have no clear coat, so the script adds one to the GLB afterwards: lacquer on
the wood (KHR_materials_clearcoat).

The models go into scenes/chess/, where they're committed with the scene (the
scene doesn't need Forma; this script only remakes them). Forma's output is
the same, byte for byte, every run, so remaking them changes only what the
script changed. The Forma scripts go into assets/models/chess-forma/ (not
committed), to read or edit and run with
`forma eval --strict --render preview.png FILE`. NAMEs pick models (pawn, rook,
knight, bishop, queen, king, board, table, room); none means all. --previews
also saves Forma's own four-view renders next to the scripts. --scene FILE
rewrites the scene (scenes/chess.scene) from the position below.

Forma runs from $FORMA if set (a forma binary, or the npm package's
bin/forma.mjs), else through npx (Node.js), which fetches it from npm the
first time. Python's standard library is all this script needs.

Units: the scripts are in millimetres (`units("mm")`, Z up); Forma writes the
GLB in metres with Y up, as glTF wants.
"""
import argparse, json, math, os, random, shutil, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FORMA_VERSION = "0.4.5"


def forma_command():
    if os.environ.get("FORMA"):
        path = os.environ["FORMA"]
        return ["node", path] if path.endswith(".mjs") else [path]
    if not shutil.which("npx"):
        sys.exit("Forma is needed: install Node.js (for npx), or set FORMA to a forma binary")
    return ["npx", "--yes", "forma-3d@" + FORMA_VERSION]


# ---------------------------------------------------------------------------
# Curves (computed here, as Forma-Pipe takes point lists)
# ---------------------------------------------------------------------------

def arc(cx, cz, r, a0, a1, n=8):
    """Points on a circle around (cx, cz), from angle a0 to a1 in degrees (0 = +r, 90 = +z)."""
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
             cz + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]


def bezier(p0, p1, p2, n=8):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1])
            for t in (i / n for i in range(n + 1))]


def base(R, c=2.5):
    """The foot every piece stands on: a plinth with a rounded edge, a bead, a cove up to the stem."""
    p = [(R, 0.0)]
    p += arc(R - 1.5, 2.0, 1.5, 0, 90, 4)
    p += arc(R - 2.6, 3.5 + 1.7, 1.7, -90, 90, 8)
    p += arc(R - 3.4, 6.9 + c, c, -90, -180, 5)
    return p  # ends at (R - 3.4 - c, 6.9 + c)


def collar(r_in, rc, z, h=2.4):
    """A rounded disc around the stem at height z."""
    return [(r_in, z)] + arc(rc - h / 2, z + h / 2, h / 2, -90, 90, 6) + [(r_in, z + h)]


def profile_text(points):
    """A lathe profile as Forma-Pipe: (radius, height) pairs, radii never below 0."""
    return "[" + ",".join("(%.3f,%.3f)" % (max(r, 0.0), z) for r, z in points) + "]"


def outline_text(points):
    """A 2D outline as Forma-Pipe."""
    return "[" + ",".join("(%.3f,%.3f)" % p for p in points) + "]"


def dedupe(points):
    out = []
    for p in points:
        if not out or abs(out[-1][0] - p[0]) > 1e-4 or abs(out[-1][1] - p[1]) > 1e-4:
            out.append(p)
    return out


# ---------------------------------------------------------------------------
# The models: each function returns Forma-Pipe (mm, Z up)
# ---------------------------------------------------------------------------

SEGS = 64


def pawn():
    p = base(14.5)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (5.6, z0 + 5), (5.0, 27.5))[1:]
    p += collar(5.0, 9.0, 27.5)
    # The head: a ball sitting on the collar.
    p += arc(0, 37.5, 7.6, -90 + 42, 90, 12)
    return "piece = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS)


def rook():
    p = base(16.5)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (10.0, z0 + 8), (10.2, 36.0))[1:]
    p += collar(10.2, 12.6, 36.0, 2.6)
    p += [(10.5, 39.6)]
    p += bezier((10.5, 39.6), (12.6, 41.0), (12.8, 44.0))[1:]
    p += [(12.8, 53.0), (0.0, 53.0)]
    return "\n".join([
        "_tower = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS),
        # Battlements: four slots across the top, then a hollow inside the crown.
        "_slots = box(5.5, 30, 8, at=(0,0,52.5)) | add(box(30, 5.5, 8, at=(0,0,52.5)))",
        "_slots2 = _slots | rot(0,0,45)",
        "piece = _tower | cut(_slots2) | cut(cyl(8.8, 6, segs=%d, at=(0,0,51.5)))" % SEGS,
    ])


def bishop():
    p = base(16.0)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (7.2, z0 + 10), (6.2, 40.0))[1:]
    p += collar(6.2, 10.6, 40.0, 2.6)
    p += [(7.0, 43.4)]
    # The mitre: an egg, widest a third of the way up, to a point.
    zc, a, b = 53.0, 8.6, 11.0
    for i in range(0, 25):
        t = math.radians(-52 + 127 * i / 24)
        p.append((a * math.cos(t) * (1 - 0.18 * max(0, math.sin(t))), zc + b * math.sin(t)))
    p += arc(0, 65.8, 2.4, -60, 90, 6)
    return "\n".join([
        "_body = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS),
        # The slit across the mitre, tilted.
        "_slit = box(1.8, 12, 9, at=(0,10,0)) | rot(0,35,0) | move(0,0,56.0)",
        "piece = _body | cut(_slit | rot(0,0,90))",
    ])


def queen():
    p = base(18.0)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (7.6, z0 + 12), (6.6, 52.0))[1:]
    p += collar(6.6, 11.6, 52.0, 2.8)
    p += collar(6.6, 9.8, 55.6, 2.0)
    # The crown: a cup flaring up and out.
    p += bezier((6.6, 57.6), (6.4, 66.0), (11.4, 72.5))[1:]
    p += [(11.4, 73.6), (9.6, 74.0)]
    p += bezier((9.6, 74.0), (6.0, 74.4), (4.2, 77.0))[1:]
    p += arc(0, 80.6, 3.0, -55, 90, 6)
    return "\n".join([
        "_body = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS),
        # The coronet's points: balls cut out round the rim leave peaks between them.
        "_notches = sphere(2.5, segs=24) | radial(8, r=11.6)",
        "_balls = sphere(1.3, segs=16) | radial(8, r=11.0) | rot(0,0,22.5) | move(0,0,74.0)",
        "piece = _body | cut(_notches | move(0,0,74.4)) | add(_balls)",
    ])


def king():
    p = base(19.0)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (8.2, z0 + 14), (7.0, 58.0))[1:]
    p += collar(7.0, 12.4, 58.0, 2.8)
    p += collar(7.0, 10.6, 61.6, 2.0)
    p += bezier((7.0, 63.6), (6.8, 70.0), (11.0, 76.0))[1:]
    p += [(11.0, 77.4), (6.0, 78.4), (4.4, 79.4), (4.4, 81.0), (0.0, 81.0)]
    return "\n".join([
        "_body = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS),
        # The cross on top.
        "_cross = box(4.4, 4.4, 14, at=(0,0,87)) | add(box(11.5, 4.4, 4.4, at=(0,0,88.5)))",
        "piece = _body | add(_cross | bevel(\"sharp\", 0.6))",
    ])


# The knight's head seen from its left: x forward (towards the muzzle), y up,
# counter-clockwise. Points marked True are corners; a Catmull-Rom spline
# runs smoothly through the others.
HORSE_KEYS = [
    (-10.0, 0.0, True), (8.5, 0.0, True), (8.0, 6.0, False), (7.4, 12.0, False), (8.4, 17.0, False),
    (11.0, 21.0, False), (15.0, 24.6, False), (18.6, 27.6, False), (20.0, 30.6, True), (19.5, 33.8, False),
    (17.0, 36.0, False), (13.0, 37.2, False), (9.5, 38.8, False), (6.4, 41.6, False), (3.6, 44.4, False),
    (0.6, 45.0, False), (-2.0, 43.2, False), (-4.6, 40.0, False),
    (-8.0, 35.6, False), (-10.8, 29.0, False), (-12.6, 21.0, False), (-12.8, 12.0, False), (-11.8, 5.0, False),
]


def horse_outline(sub=4):
    keys, n, out = HORSE_KEYS, len(HORSE_KEYS), []
    for i in range(n):
        p1, p2 = keys[i], keys[(i + 1) % n]
        p0 = p1 if p1[2] else keys[i - 1]
        p3 = p2 if p2[2] else keys[(i + 2) % n]
        for j in range(sub):
            t = j / sub
            out.append(tuple(0.5 * ((2 * p1[k]) + (-p0[k] + p2[k]) * t + (2 * p0[k] - 5 * p1[k] + 4 * p2[k] - p3[k]) * t * t
                                    + (-p0[k] + 3 * p1[k] - 3 * p2[k] + p3[k]) * t ** 3) for k in (0, 1)))
    return out


def inset(poly, d):
    """Moves each edge of a counter-clockwise polygon inwards by d (mitred corners, limited)."""
    n, out = len(poly), []
    for i in range(n):
        p0, p1, p2 = poly[i - 1], poly[i], poly[(i + 1) % n]

        def normal(a, b):
            dx, dy = b[0] - a[0], b[1] - a[1]
            length = math.hypot(dx, dy)
            return (-dy / length, dx / length)
        n0, n1 = normal(p0, p1), normal(p1, p2)
        bx, by = n0[0] + n1[0], n0[1] + n1[1]
        bl = math.hypot(bx, by) or 1.0
        bx, by = bx / bl, by / bl
        k = d / max(bx * n0[0] + by * n0[1], 0.35)
        out.append((p1[0] + bx * k, p1[1] + by * k))
    return out


def knight():
    p = base(16.5)
    r0, z0 = p[-1]
    p += bezier((r0, z0), (10.5, z0 + 3), (10.8, 14.5))[1:]
    p += collar(10.8, 13.4, 14.5, 2.6)
    p += [(0.0, 17.1)]
    outline = [(x - 0.8, y) for x, y in horse_outline()]
    # The head: copies of the outline lofted together through its thickness.
    # Towards the faces they're inset (rounding the edges: Forma's bevel
    # doesn't take this concave shape) and shorter at the front, so the head
    # narrows to the muzzle. (A lattice deform would do that too, but booleans
    # after one fail.)
    back = min(x for x, _ in outline)

    def section(z, d, shrink):
        return "(%.2f,%s)" % (z, outline_text([(back + (x - back) * shrink, y) for x, y in inset(outline, d)]))
    profile = [(0.0, 0.0, 1.0), (3.0, 0.0, 0.96), (5.2, 0.2, 0.89), (6.7, 0.9, 0.82), (7.5, 2.1, 0.76)]
    loft = ",".join([section(-z, d, k) for z, d, k in reversed(profile[1:])] + [section(z, d, k) for z, d, k in profile[1:]])
    return "\n".join([
        "_foot = revolve(%s, segs=%d)" % (profile_text(dedupe(p)), SEGS),
        "_head = loft([%s], segs=128)" % loft,
        # Eyes: a dimple each side.
        "_eyes = sphere(1.4, segs=16, at=[(3.6,39.2,6.1),(3.6,39.2,-6.1)])",
        # Ears: two cones on the crown, leaning back a little.
        "_ear = cone(1.8, 0.35, 6.0, segs=16) | rot(-90,0,0) | rot(0,0,12)",
        "_ears = _ear | move(0.0,42.4,2.8) | add(_ear | move(0.0,42.4,-2.8))",
        "_head2 = _head | cut(_eyes) | add(_ears) | rot(90,0,0) | move(0,0,12.0)",
        "piece = _foot | add(_head2)",
    ])


PIECES = {"pawn": pawn, "rook": rook, "knight": knight, "bishop": bishop, "queen": queen, "king": king}
# glTF colours are linear: Forma converts the sRGB colour given to mat() itself.
COLOURS = {
    "white": 'mat("boxwood", color=(0.90,0.80,0.62), metallic=0.0, roughness=0.42)',
    "black": 'mat("ebony", color=(0.10,0.07,0.06), metallic=0.0, roughness=0.32)',
}


SQUARE = 57.0  # mm: a tournament board's squares; a king is 1.65 squares tall
BORDER = 30.0
THICK = 20.0


def board():
    """The board: a walnut frame, maple and walnut squares inlaid a hair proud of
    it, and the files and ranks in maple on the border."""
    size = 8 * SQUARE + 2 * BORDER
    light, dark = [], []
    for f in range(8):
        for r in range(8):
            (dark if (f + r) % 2 == 0 else light).append(((f - 3.5) * SQUARE, (r - 3.5) * SQUARE))
    # A hair apart, so diagonal neighbours don't touch (which wouldn't be a
    # watertight solid).
    sq = SQUARE - 0.4

    def squares(cells):
        return "box(%.1f, %.1f, 1.0, z0=%.1f, at=[%s])" % (sq, sq, THICK, ",".join("(%.1f,%.1f,%.1f)" % (x, y, THICK + 0.5) for x, y in cells))
    edge = 4 * SQUARE + BORDER / 2
    labels = []
    for i in range(8):
        labels.append('text3d("%s", height=11, depth=0.6) | move(%.1f,%.1f,%.1f)' % ("abcdefgh"[i], (i - 3.5) * SQUARE, -edge, THICK))
        labels.append('text3d("%d", height=11, depth=0.6) | move(%.1f,%.1f,%.1f)' % (i + 1, -edge, (i - 3.5) * SQUARE, THICK))
    return "\n".join([
        'units("mm")',
        'frame = box(%.1f, %.1f, %.1f, z0=0) | bevel("top_rim", 2.5, segs=3) | mat("walnut frame", color=(0.26,0.15,0.08), roughness=0.38)' % (size, size, THICK),
        'light_squares = %s | mat("maple", color=(0.86,0.71,0.49), roughness=0.36)' % squares(light),
        'dark_squares = %s | mat("walnut", color=(0.40,0.23,0.12), roughness=0.36)' % squares(dark),
        '_l0 = %s' % labels[0],
        'labels = _l0 | %s | mat("maple inlay", color=(0.86,0.71,0.49), roughness=0.36)' % " | ".join("add(%s)" % l for l in labels[1:]),
    ]) + "\n"


def table():
    """A plain oak table for the board to stand on, 75 cm high."""
    top_h, height, half = 32.0, 750.0, 450.0
    leg = 380.0
    return "\n".join([
        'units("mm")',
        '_top = box(%.1f, %.1f, %.1f, z0=%.1f) | bevel("outer_rim", 6, segs=3)' % (2 * half, 2 * half, top_h, height - top_h),
        '_leg = cone(24, 17, %.1f, segs=32, at=(0,0,%.1f))' % (height - top_h, (height - top_h) / 2),
        '_legs = _leg | move(%.1f,%.1f,0) | add(_leg | move(%.1f,%.1f,0)) | add(_leg | move(%.1f,%.1f,0)) | add(_leg | move(%.1f,%.1f,0))'
        % (leg, leg, -leg, leg, leg, -leg, -leg, -leg),
        '_apron = box(%.1f, 22, 90, at=(0,%.1f,%.1f)) | add(box(%.1f, 22, 90, at=(0,%.1f,%.1f))) | add(box(22, %.1f, 90, at=(%.1f,0,%.1f))) | add(box(22, %.1f, 90, at=(%.1f,0,%.1f)))'
        % (2 * leg, leg, height - top_h - 45, 2 * leg, -leg, height - top_h - 45, 2 * leg, leg, height - top_h - 45, 2 * leg, -leg, height - top_h - 45),
        'table = _top | add(_legs) | add(_apron) | mat("oak", color=(0.50,0.39,0.29), roughness=0.45)',
    ]) + "\n"


def room():
    """A floor of oak planks, 6 m square, in three tones, the joints staggered,
    and plastered walls on two sides with skirting boards (the other two are
    left open, for the sun to come in and the camera to look from)."""
    width, length, half = 140.0, 6000.0, 3000.0
    tones = [[], [], []]
    n = int(2 * half / width)
    for i in range(n):
        x = -half + (i + 0.5) * width
        # Each row is two planks, cut at a different place.
        cut = -half + ((i * 1471) % 4000) + 1000
        for k, (a, b) in enumerate(((-half, cut), (cut, half))):
            tones[(i * 7 + k * 3) % 3].append((x, (a + b) / 2, b - a))
    parts = []
    for t, planks in enumerate(tones):
        boxes = ["box(%.1f, %.1f, 18, z0=-18, at=(%.1f,%.1f,-9))" % (width - 3, l - 3, x, y) for x, y, l in planks]
        parts.append("floor_%d = %s | %s | mat(\"oak floor %d\", color=%s, roughness=0.55)"
                     % (t, boxes[0], " | ".join("add(%s)" % b for b in boxes[1:]), t,
                        ["(0.55,0.38,0.24)", "(0.50,0.34,0.21)", "(0.60,0.43,0.28)"][t]))
    # Walls behind the board (Forma's +y is glTF's -z) and to white's left.
    wall_h, t = 2700.0, 120.0
    parts.append('walls = box(%.1f, %.1f, %.1f, z0=0, at=(0,%.1f,%.1f)) | add(box(%.1f, %.1f, %.1f, z0=0, at=(%.1f,0,%.1f))) | mat("plaster", color=(0.80,0.76,0.68), roughness=0.9)'
                 % (2 * half, t, wall_h, half + t / 2, wall_h / 2, t, 2 * half + 2 * t, wall_h, -half - t / 2, wall_h / 2))
    parts.append('skirting = box(%.1f, 16, 110, z0=0, at=(0,%.1f,55)) | add(box(16, %.1f, 110, z0=0, at=(%.1f,0,55))) | mat("painted skirting", color=(0.92,0.90,0.85), roughness=0.4)'
                 % (2 * half, half - 8, 2 * half, -half + 8))
    return 'units("mm")\n' + "\n".join(parts) + "\n"


# ---------------------------------------------------------------------------
# After Forma
# ---------------------------------------------------------------------------

# Lacquer: a clear coat over the wood, which Forma's mat() has no setting for,
# so it's written into the GLB afterwards (KHR_materials_clearcoat).
CLEARCOAT = {
    "oak floor 0": (0.4, 0.2), "oak floor 1": (0.4, 0.2), "oak floor 2": (0.4, 0.2),
    "boxwood": (0.5, 0.12), "ebony": (1.0, 0.06),
    "maple": (0.7, 0.10), "walnut": (0.7, 0.10), "walnut frame": (0.8, 0.08), "maple inlay": (0.7, 0.10),
}


def add_clearcoat(path):
    data = open(path, "rb").read()
    magic, version, _ = struct.unpack("<III", data[:12])
    json_len, json_type = struct.unpack("<II", data[12:20])
    doc = json.loads(data[20:20 + json_len])
    rest = data[20 + json_len:]  # the binary chunk, untouched
    used = False
    for m in doc.get("materials", []):
        if m.get("name") in CLEARCOAT:
            coat, rough = CLEARCOAT[m["name"]]
            m.setdefault("extensions", {})["KHR_materials_clearcoat"] = {"clearcoatFactor": coat, "clearcoatRoughnessFactor": rough}
            used = True
    if used:
        doc["extensionsUsed"] = sorted(set(doc.get("extensionsUsed", []) + ["KHR_materials_clearcoat"]))
    text = json.dumps(doc, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    out = struct.pack("<II", len(text), json_type) + text + rest
    open(path, "wb").write(struct.pack("<III", magic, version, 12 + len(out)) + out)




def run_forma(name, script, out_dir, src_dir, scene, previews):
    """Writes a model's Forma-Pipe script and has Forma make its GLB. --strict
    makes Forma check the result is a watertight solid, and refuse it if not."""
    os.makedirs(src_dir, exist_ok=True)
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(src_dir, name + ".forma")
    with open(path, "w") as f:
        f.write(script)
    glb = os.path.join(out_dir, name + ".glb")
    # Without --scene, Forma exports only the last part; the board and the
    # room are several parts (one per material).
    args = forma_command() + ["eval", "--strict", "--out", glb] + (["--scene"] if scene else [])
    if previews:
        args += ["--render", os.path.join(src_dir, name + ".png")]
    result = subprocess.run(args + [path], capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit("Forma failed on %s:\n%s%s" % (path, result.stdout, result.stderr))
    add_clearcoat(glb)
    print("  %s.glb" % name)


# ---------------------------------------------------------------------------
# The scene
# ---------------------------------------------------------------------------

POSITION = {
    "white": {"king": ["g1"], "queen": ["d1"], "rook": ["a1", "f1"], "bishop": ["c1"], "knight": ["b1", "f3"],
              "pawn": ["a2", "b2", "c2", "d2", "e4", "f2", "g2", "h2"]},
    "black": {"king": ["e8"], "queen": ["d8"], "rook": ["a8", "h8"], "bishop": ["c8", "f8"], "knight": ["g8"],
              "pawn": ["a6", "b7", "c7", "c6", "e5", "f7", "g7", "h7"]},
}
SQUARE_M = SQUARE / 1000          # the board's squares, in metres
SURFACE_M = (THICK + 1.0) / 1000  # the squares' top, above the board's origin



def scene_text():
    random.seed(4)
    out = [
        "# A game of chess in progress, on a table. The pieces, board and table were",
        "# modelled with Forma by tools/chess/make_chess.py, which also wrote this file:",
        "# change the script rather than this. The pieces stand in the board's space,",
        "# so moving or turning the board takes them along. Units are metres.",
        "#",
        "# The position: 1.e4 e5 2.Nf3 Nc6 3.Bb5 a6 4.Bxc6 dxc6 5.O-O, the Ruy Lopez's",
        "# exchange variation, black to move. The two pieces taken lie by the board.",
        "",
        "[scene]",
        "camera = 0.25 1.08 0.44 -29 -35",
        "sun = 0.6 0.55 0.3              # low afternoon sun through a window",
        "sun_intensity = 2",
        "",
        "[entity]",
        "name = room",
        "model = chess/room.glb",
        "",
        "[entity]",
        "name = table",
        "model = chess/table.glb",
        "",
        "[entity]",
        "name = board",
        "parent = table",
        "model = chess/board.glb",
        "position = 0 0.75 0",
        "rotation = 3 0 0",
        "",
        "# A warm lamp hanging over the table.",
        "[entity]",
        "name = lamp",
        "parent = table",
        "position = -0.15 1.55 -0.1",
        "light = point",
        "color = 1 0.78 0.55",
        "intensity = 4",
        "shadow = true",
        "",
    ]
    for colour, pieces in POSITION.items():
        for kind, squares in pieces.items():
            for sq in squares:
                f, r = ord(sq[0]) - ord("a"), int(sq[1]) - 1
                # Not quite centred, as a hand puts them down.
                x = (f - 3.5) * SQUARE_M + random.uniform(-0.003, 0.003)
                z = -(r - 3.5) * SQUARE_M + random.uniform(-0.003, 0.003)
                yaw = random.uniform(0, 360)
                if kind == "knight":  # the head faces the other side
                    # (white's turned a little towards the camera, showing a profile)
                    yaw = (65 if colour == "white" else -90) + random.uniform(-10, 10)
                out += ["[entity]", "name = %s_%s_%s" % (colour, kind, sq), "parent = board",
                        "model = chess/%s_%s.glb" % (colour, kind),
                        "position = %.4f %.4f %.4f" % (x, SURFACE_M, z), "rotation = %.1f 0 0" % yaw, ""]
    # The captured pieces, lying on the table: tipped over (roll) a little past
    # level, as the head is narrower than the foot, then turned (yaw).
    out += [
        "[entity]", "name = taken_black_knight", "parent = table", "model = chess/black_knight.glb",
        "position = 0.33 0.7663 0.16", "rotation = 205 0 101", "",
        "[entity]", "name = taken_white_bishop", "parent = table", "model = chess/white_bishop.glb",
        "position = -0.33 0.7658 -0.15", "rotation = 20 0 98", "",
    ]
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description="Models a chess set with Forma.")
    parser.add_argument("--out", default=os.path.join(ROOT, "scenes", "chess"))
    parser.add_argument("--scripts", default=os.path.join(ROOT, "assets", "models", "chess-forma"))
    parser.add_argument("--previews", action="store_true")
    parser.add_argument("--scene", metavar="FILE")
    parser.add_argument("names", nargs="*")
    args = parser.parse_args()
    if args.scene:
        with open(args.scene, "w") as f:
            f.write(scene_text())
        print("Wrote", args.scene)
        if not args.names:
            return
    everything = list(PIECES) + ["board", "table", "room"]
    names = args.names or everything
    for name in names:
        if name not in everything:
            sys.exit("Unknown model %s (one of %s)" % (name, ", ".join(everything)))
    print("Modelling with Forma into %s:" % args.out)
    for name in names:
        if name in PIECES:
            body = PIECES[name]()
            for colour, mat in COLOURS.items():
                script = 'units("mm")\n%s\n%s_%s = piece | %s\n' % (body, colour, name, mat)
                run_forma("%s_%s" % (colour, name), script, args.out, args.scripts, False, args.previews and colour == "white")
        else:
            script = {"board": board, "table": table, "room": room}[name]()
            run_forma(name, script, args.out, args.scripts, name != "table", args.previews)


if __name__ == "__main__":
    main()
