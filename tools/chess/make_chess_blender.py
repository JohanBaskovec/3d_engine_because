"""Models the chess set of make_chess.py with Blender instead of Forma.

    blender -b --factory-startup --python tools/chess/make_chess_blender.py -- [--out DIR] [--scene FILE] [NAME...]

Writes the GLB files into scenes/chess_blender/ (or --out), and with --scene
the scene file that places them (scenes/chess_blender.scene). Needs Blender
4.1 or newer (made with 5.3); nothing else.

The design is make_chess.py's: the pieces' lathe profiles, the knight's
outline, the sizes and the colours come from there, so the two sets can be
compared shape for shape. Only the modelling is Blender's:

- a lathe is a bmesh spin of the profile round the axis;
- cut-outs and additions are Boolean modifiers with the exact solver, which
  works on the meshes' real intersection (the fast solver guesses);
- the knight's head is its outline extruded, then rounded by a Bevel modifier
  and narrowed towards the muzzle by a Lattice: two steps Forma couldn't do on
  this concave shape (its bevel fails, and booleans after its lattice break);
- the labels are text objects turned into meshes;
- the lacquer is the Principled BSDF's coat, which the glTF exporter writes as
  KHR_materials_clearcoat (make_chess.py has to patch that into Forma's files).

Left alone, Blender's files differ from run to run: the triangles come out in
another order, and a boolean's faces start at another corner, so a quad can
split along the other diagonal and a few normals move. finish() rebuilds each
mesh from sorted corners and splits it into triangles itself, and
canonical_order() recomputes the normals and sorts the vertices and triangles
of each written file: the same script then gives the same bytes, and
regenerating doesn't churn the committed files.
"""
import argparse
import importlib.util
import json
import math
import os
import struct
import sys
import time

import bmesh
import bpy
from mathutils import Matrix, Vector

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True  # no __pycache__ next to make_chess.py
_spec = importlib.util.spec_from_file_location("make_chess", os.path.join(HERE, "make_chess.py"))
mc = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mc)

MM = 0.001  # modelled in millimetres like make_chess.py, exported in metres
SEGS = 64   # steps round a lathe, as in make_chess.py
OUT = None  # set by main()


# --------------------------------------------------------------------------- helpers

def clear():
    """Empties the file between models (Blender would otherwise call the next
    piece's material "ebony.001")."""
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    for m in list(bpy.data.meshes):
        bpy.data.meshes.remove(m)
    for m in list(bpy.data.materials):
        bpy.data.materials.remove(m)


def obj_from_bm(name, bm):
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    o = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(o)
    return o


def transformed(bm, *matrices):
    """Applies matrices in order (the first one first)."""
    m = Matrix.Identity(4)
    for t in matrices:
        m = t @ m
    bmesh.ops.transform(bm, matrix=m, verts=bm.verts)
    return bm


def T(x, y, z):
    return Matrix.Translation((x, y, z))


def R(axis, deg):
    return Matrix.Rotation(math.radians(deg), 4, axis)


def box(sx, sy, sz, at=(0, 0, 0)):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    return transformed(bm, Matrix.Diagonal((sx, sy, sz, 1)), T(*at))


def cylinder(r, h, at=(0, 0, 0), segs=SEGS):
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=segs, radius1=r, radius2=r, depth=h)
    return transformed(bm, T(*at))


def cone(r1, r2, h, segs=16):
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=segs, radius1=r1, radius2=r2, depth=h)
    return bm


def sphere(r, at=(0, 0, 0), segs=24):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=segs, v_segments=segs // 2, radius=r)
    return transformed(bm, T(*at))


def lathe(name, profile):
    """Turns a (radius, height) profile round Z, closed to the axis at both ends."""
    pts = [(0.0, profile[0][1])] + profile + ([] if profile[-1][0] < 1e-6 else [(0.0, profile[-1][1])])
    bm = bmesh.new()
    verts = [bm.verts.new((r, 0.0, z)) for r, z in pts]
    edges = [bm.edges.new((verts[i], verts[i + 1])) for i in range(len(verts) - 1)]
    bmesh.ops.spin(bm, geom=verts + edges, cent=(0, 0, 0), axis=(0, 0, 1), angle=2 * math.pi, steps=SEGS)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    return obj_from_bm(name, bm)


def boolean(target, cutter_bm, operation, self_overlap=False):
    """target = target - cutter or target + cutter, with the exact solver.
    self_overlap: the cutter's own pieces overlap (the rook's crossed slots),
    which the solver must be told, or it returns nothing; it's slower."""
    cutter = obj_from_bm("cutter", cutter_bm)
    mod = target.modifiers.new("bool", "BOOLEAN")
    mod.operation = operation
    mod.solver = "EXACT"
    mod.use_self = self_overlap
    mod.object = cutter
    apply_modifiers(target)
    bpy.data.objects.remove(cutter, do_unlink=True)


def apply_modifiers(o):
    """Bakes the object's modifiers into its mesh."""
    dg = bpy.context.evaluated_depsgraph_get()
    me = bpy.data.meshes.new_from_object(o.evaluated_get(dg))
    me.materials.clear()  # the boolean leaves an empty slot for the cutter's faces
    o.modifiers.clear()
    old = o.data
    o.data = me
    bpy.data.meshes.remove(old)


def finish(o, smooth_angle=35):
    """Millimetres to metres, then smooth shading except across edges sharper
    than smooth_angle (the glTF gets split normals there)."""
    o.data.transform(Matrix.Scale(MM, 4))
    # Triangles chosen here, the same way on every run: left to the exporter, a
    # quad's diagonal varied (and with it the normals). A boolean's faces also
    # start at a different corner from run to run, so each face is rebuilt to
    # start at its lowest corner (by coordinates), the vertices and faces made
    # in sorted order, before splitting quads along a fixed diagonal.
    bm = bmesh.new()
    bm.from_mesh(o.data)
    faces = []
    for f in bm.faces:
        corners = [tuple(v.co) for v in f.verts]
        k = corners.index(min(corners))
        faces.append((corners[k:] + corners[:k], f.material_index))
    bm.free()
    bm = bmesh.new()
    verts = {co: None for co in sorted({co for corners, _ in faces for co in corners})}
    for co in verts:
        verts[co] = bm.verts.new(co)
    for corners, material_index in sorted(faces):
        if len(set(corners)) == len(corners):  # (a sliver whose corners meet has no area)
            bm.faces.new([verts[co] for co in corners]).material_index = material_index
    bmesh.ops.triangulate(bm, faces=bm.faces, quad_method="FIXED", ngon_method="EAR_CLIP")
    bm.to_mesh(o.data)
    bm.free()
    # A boolean leaves a few corners at the same place; joined, they can make
    # the same triangle twice. validate() removes such duplicates.
    o.data.validate()
    for p in o.data.polygons:
        p.use_smooth = True
        if len(o.data.materials) == 1:
            p.material_index = 0  # booleans give the cutters' faces their own slots
    o.data.set_sharp_from_angle(angle=math.radians(smooth_angle))


def srgb_to_linear(c):
    """Colours are picked in sRGB (as in make_chess.py); materials are linear."""
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def material(name, srgb, roughness):
    m = bpy.data.materials.new(name)
    bsdf = m.node_tree.nodes["Principled BSDF"]
    bsdf.inputs["Base Color"].default_value = [srgb_to_linear(c) for c in srgb] + [1.0]
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Roughness"].default_value = roughness
    coat = mc.CLEARCOAT.get(name)
    if coat:
        bsdf.inputs["Coat Weight"].default_value = coat[0]
        bsdf.inputs["Coat Roughness"].default_value = coat[1]
    return m


def export(name, objects):
    """Writes the objects as OUT/name.glb (Y up), in a fixed order."""
    bpy.ops.object.select_all(action="DESELECT")
    for o in objects:
        o.select_set(True)
    bpy.ops.export_scene.gltf(filepath=os.path.join(OUT, name + ".glb"), export_format="GLB", use_selection=True,
                              export_yup=True, export_apply=True, export_materials="EXPORT")
    canonical_order(os.path.join(OUT, name + ".glb"))


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def canonical_order(path):
    """Makes a GLB the same bytes on every run, in place.

    Blender writes the same triangles in a different order from run to run, and
    after a boolean a few normals differ in the fourth decimal. So, for each
    primitive: the normals are worked out again from the triangles, visited in a
    fixed order (each vertex's normal is the average of its triangles' normals,
    weighted by the triangle's angle at that vertex, as Blender does: the
    exporter has already split vertices along sharp edges, so a vertex's
    triangles are exactly its smooth fan); then the vertices are sorted by their
    bytes (position first), and the triangles by their indices, each rotated to
    start at its smallest index, which keeps its winding (its front face). The
    file keeps its size and its JSON."""
    with open(path, "rb") as f:
        data = bytearray(f.read())
    json_len = struct.unpack_from("<I", data, 12)[0]
    gltf = json.loads(data[20:20 + json_len])
    binary = 20 + json_len + 8  # the BIN chunk's data, after its length and type
    sizes = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
    counts = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}

    def place(accessor):
        acc = gltf["accessors"][accessor]
        view = gltf["bufferViews"][acc["bufferView"]]
        size = sizes[acc["componentType"]] * counts[acc["type"]]
        assert view.get("byteStride", size) == size  # Blender packs attributes tightly
        return binary + view.get("byteOffset", 0) + acc.get("byteOffset", 0), size, acc["count"]

    # The exporter shares an index buffer between primitives whose indices are
    # the same (the light and dark squares: 32 boxes each). Sorting one
    # primitive's vertices would scramble the other's triangles, so those are
    # left alone: boxes made in a loop come out in the same order every run.
    users = {}
    for mesh in gltf["meshes"]:
        for prim in mesh["primitives"]:
            users[prim["indices"]] = users.get(prim["indices"], 0) + 1
    for mesh in gltf["meshes"]:
        for prim in mesh["primitives"]:
            if users[prim["indices"]] > 1:
                continue
            names = sorted(prim["attributes"], key=lambda name: (name != "POSITION", name))
            attributes = {name: place(prim["attributes"][name]) for name in names}
            at, _, n = attributes["POSITION"]
            pos = [struct.unpack_from("<3f", data, at + 12 * i) for i in range(n)]
            idx_at, size, count = place(prim["indices"])
            fmt = "<%d%s" % (count, {1: "B", 2: "H", 4: "I"}[size])
            idx = struct.unpack_from(fmt, data, idx_at)
            tris = [idx[i:i + 3] for i in range(0, count, 3)]

            # The normals, again.
            def turned(t):
                a, b, c = t
                return min((a, b, c), (b, c, a), (c, a, b), key=lambda r: [pos[v] for v in r])
            normal = [[0.0, 0.0, 0.0] for _ in range(n)]
            for t in sorted((turned(t) for t in tris), key=lambda r: [pos[v] for v in r]):
                # (in Python's doubles: mathutils works in single precision)
                p = [pos[v] for v in t]
                face = cross(sub(p[1], p[0]), sub(p[2], p[0]))
                length = math.sqrt(dot(face, face))
                if length == 0.0:
                    continue
                for k in range(3):
                    e1, e2 = sub(p[(k + 1) % 3], p[k]), sub(p[(k + 2) % 3], p[k])
                    angle = math.atan2(math.sqrt(dot(cross(e1, e2), cross(e1, e2))), dot(e1, e2))
                    for axis in range(3):
                        normal[t[k]][axis] += face[axis] / length * angle
            if "NORMAL" in attributes:
                at = attributes["NORMAL"][0]
                for i, v in enumerate(normal):
                    length = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) or 1.0
                    struct.pack_into("<3f", data, at + 12 * i, v[0] / length, v[1] / length, v[2] / length)

            # The vertices in order, then the triangles.
            rows = [[bytes(data[a + i * sz:a + (i + 1) * sz]) for i in range(n)] for a, sz, _ in attributes.values()]
            order = sorted(range(n), key=lambda v: [r[v] for r in rows])
            new_index = [0] * n
            for new, old in enumerate(order):
                new_index[old] = new
            for (a, sz, _), r in zip(attributes.values(), rows):
                data[a:a + n * sz] = b"".join(r[old] for old in order)
            tris = sorted(min((a, b, c), (b, c, a), (c, a, b))
                          for a, b, c in ([new_index[v] for v in t] for t in tris))
            struct.pack_into(fmt, data, idx_at, *[v for t in tris for v in t])
    with open(path, "wb") as f:
        f.write(data)


# --------------------------------------------------------------------------- pieces

def profile_of(fn):
    """Each of make_chess.py's piece functions builds its lathe profile and hands
    it to profile_text to write Forma code: catch the points on the way."""
    caught = []
    real = mc.profile_text
    mc.profile_text = lambda pts: caught.append(pts) or ""
    try:
        fn()
    finally:
        mc.profile_text = real
    return [(max(r, 0.0), z) for r, z in caught[0]]


def pawn():
    return lathe("pawn", profile_of(mc.pawn))


def rook():
    o = lathe("rook", profile_of(mc.rook))
    slots = box(5.5, 30, 8, (0, 0, 52.5))
    bmesh.ops.create_cube(slots, size=1.0, matrix=T(0, 0, 52.5) @ Matrix.Diagonal((30, 5.5, 8, 1)))
    transformed(slots, R("Z", 45))
    boolean(o, slots, "DIFFERENCE", self_overlap=True)
    boolean(o, cylinder(8.8, 6, (0, 0, 51.5)), "DIFFERENCE")
    return o


def bishop():
    o = lathe("bishop", profile_of(mc.bishop))
    slit = transformed(box(1.8, 12, 9, (0, 10, 0)), R("Y", 35), T(0, 0, 56.0), R("Z", 90))
    boolean(o, slit, "DIFFERENCE")
    return o


def queen():
    o = lathe("queen", profile_of(mc.queen))
    notches = bmesh.new()
    balls = bmesh.new()
    for i in range(8):
        a = 2 * math.pi * i / 8
        bmesh.ops.create_uvsphere(notches, u_segments=24, v_segments=12, radius=2.5,
                                  matrix=Matrix.Translation((11.6 * math.cos(a), 11.6 * math.sin(a), 74.4)))
        b = a + math.radians(22.5)
        bmesh.ops.create_uvsphere(balls, u_segments=16, v_segments=8, radius=1.3,
                                  matrix=Matrix.Translation((11.0 * math.cos(b), 11.0 * math.sin(b), 74.0)))
    boolean(o, notches, "DIFFERENCE")
    boolean(o, balls, "UNION")
    return o


def king():
    o = lathe("king", profile_of(mc.king))
    cross = obj_from_bm("cross", box(4.4, 4.4, 14, (0, 0, 87)))
    boolean(cross, box(11.5, 4.4, 4.4, (0, 0, 88.5)), "UNION")
    bev = cross.modifiers.new("bevel", "BEVEL")
    bev.width, bev.segments, bev.limit_method = 0.6, 1, "ANGLE"
    apply_modifiers(cross)
    bm = bmesh.new()
    bm.from_mesh(cross.data)
    bpy.data.objects.remove(cross, do_unlink=True)
    boolean(o, bm, "UNION")
    return o


def knight():
    o = lathe("knight", profile_of(mc.knight))
    outline = [(x - 0.8, y) for x, y in mc.horse_outline()]
    half = 7.5
    # The head: the outline as a face, extruded through its thickness...
    bm = bmesh.new()
    face = bm.faces.new([bm.verts.new((x, y, -half)) for x, y in outline])
    ext = bmesh.ops.extrude_face_region(bm, geom=[face])
    bmesh.ops.translate(bm, vec=(0, 0, 2 * half), verts=[v for v in ext["geom"] if isinstance(v, bmesh.types.BMVert)])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    head = obj_from_bm("head", bm)
    # ...its edges rounded (Blender's bevel takes the concave outline)...
    bev = head.modifiers.new("bevel", "BEVEL")
    bev.width, bev.segments, bev.limit_method, bev.angle_limit = 2.1, 3, "ANGLE", math.radians(50)
    bev.harden_normals = False
    apply_modifiers(head)
    # ...narrowed towards the muzzle and the ears by a lattice.
    xs, ys = [x for x, _ in outline], [y for _, y in outline]
    lat_data = bpy.data.lattices.new("cage")
    lat_data.points_u = lat_data.points_v = lat_data.points_w = 2
    lat = bpy.data.objects.new("cage", lat_data)
    bpy.context.scene.collection.objects.link(lat)
    lat.location = ((min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2, 0)
    lat.scale = (max(xs) - min(xs) + 0.2, max(ys) - min(ys) + 0.2, 2 * half + 0.2)
    for p in lat_data.points:
        u, v, w = p.co  # -0.5 or 0.5
        squeeze = (0.76 if u > 0 else 1.0) * (0.9 if v > 0 else 1.0)
        p.co_deform = Vector((u, v, w * squeeze))
    mod = head.modifiers.new("lattice", "LATTICE")
    mod.object = lat
    apply_modifiers(head)
    bpy.data.objects.remove(lat, do_unlink=True)
    # Eyes and ears, then stood up on the foot.
    boolean(head, sphere(1.4, (3.6, 39.2, 5.4), 16), "DIFFERENCE")
    boolean(head, sphere(1.4, (3.6, 39.2, -5.4), 16), "DIFFERENCE")
    for z in (2.8, -2.8):
        boolean(head, transformed(cone(1.8, 0.35, 6.0), T(0, 0, 3.0), R("X", -90), R("Z", 12), T(0.0, 42.4, z)), "UNION")
    bm = bmesh.new()
    bm.from_mesh(head.data)
    transformed(bm, R("X", 90), T(0, 0, 12.0))
    bpy.data.objects.remove(head, do_unlink=True)
    boolean(o, bm, "UNION")
    return o


PIECES = {"pawn": pawn, "rook": rook, "knight": knight, "bishop": bishop, "queen": queen, "king": king}
# The same woods as make_chess.py's COLOURS (there they're Forma code).
COLOURS = {"white": ("boxwood", (0.90, 0.80, 0.62), 0.42), "black": ("ebony", (0.10, 0.07, 0.06), 0.32)}


# --------------------------------------------------------------------------- board, table, room

def board():
    """The same board as make_chess.py's: frame, inlaid squares, labels."""
    S, BORDER, THICK = mc.SQUARE, mc.BORDER, mc.THICK
    size = 8 * S + 2 * BORDER
    frame_bm = box(size, size, THICK, (0, 0, THICK / 2))
    top = [e for e in frame_bm.edges if all(abs(v.co.z - THICK) < 1e-6 for v in e.verts)]
    bmesh.ops.bevel(frame_bm, geom=top, offset=2.5, segments=3, affect="EDGES", profile=0.5)
    frame = obj_from_bm("frame", frame_bm)
    frame.data.materials.append(material("walnut frame", (0.26, 0.15, 0.08), 0.38))
    objs = [frame]
    for name, mat, parity in (("light_squares", material("maple", (0.86, 0.71, 0.49), 0.36), 1),
                              ("dark_squares", material("walnut", (0.40, 0.23, 0.12), 0.36), 0)):
        bm = bmesh.new()
        for f in range(8):
            for r in range(8):
                if (f + r) % 2 == parity:
                    bmesh.ops.create_cube(bm, size=1.0, matrix=T((f - 3.5) * S, (r - 3.5) * S, THICK + 0.5)
                                          @ Matrix.Diagonal((S - 0.4, S - 0.4, 1.0, 1)))
        o = obj_from_bm(name, bm)
        o.data.materials.append(mat)
        objs.append(o)
    # The files and ranks: text objects, made meshes.
    edge = 4 * S + BORDER / 2
    label_mat = material("maple inlay", (0.86, 0.71, 0.49), 0.36)
    bm = bmesh.new()
    for i in range(8):
        for text, at in (("abcdefgh"[i], ((i - 3.5) * S, -edge)), (str(i + 1), (-edge, (i - 3.5) * S))):
            curve = bpy.data.curves.new("label", "FONT")
            curve.body, curve.size, curve.extrude = text, 15.5, 0.3
            curve.align_x, curve.align_y = "CENTER", "CENTER"
            t = bpy.data.objects.new("label", curve)
            bpy.context.scene.collection.objects.link(t)
            me = bpy.data.meshes.new_from_object(t.evaluated_get(bpy.context.evaluated_depsgraph_get()))
            me.transform(T(at[0], at[1], THICK + 0.3))
            bm.from_mesh(me)
            bpy.data.objects.remove(t, do_unlink=True)
            bpy.data.meshes.remove(me)
    labels = obj_from_bm("labels", bm)
    labels.data.materials.append(label_mat)
    objs.append(labels)
    for o in objs:
        finish(o)
    return objs


def table():
    """make_chess.py's oak table."""
    top_h, height, half, leg = 32.0, 750.0, 450.0, 380.0
    bm = box(2 * half, 2 * half, top_h, (0, 0, height - top_h / 2))
    rims = [e for e in bm.edges if abs(e.verts[0].co.z - e.verts[1].co.z) < 1e-6]
    bmesh.ops.bevel(bm, geom=rims, offset=6, segments=3, affect="EDGES", profile=0.5)
    o = obj_from_bm("table", bm)
    h = height - top_h
    for x, y in ((leg, leg), (-leg, leg), (leg, -leg), (-leg, -leg)):
        boolean(o, transformed(cone(24, 17, h, 32), T(x, y, h / 2)), "UNION")
    for b in (box(2 * leg, 22, 90, (0, leg, h - 45)), box(2 * leg, 22, 90, (0, -leg, h - 45)),
              box(22, 2 * leg, 90, (leg, 0, h - 45)), box(22, 2 * leg, 90, (-leg, 0, h - 45))):
        boolean(o, b, "UNION")
    o.data.materials.append(material("oak", (0.50, 0.39, 0.29), 0.45))
    finish(o)
    return [o]


def room():
    """make_chess.py's floor of oak planks, walls and skirting boards."""
    width, half = 140.0, 3000.0
    tones = [bmesh.new() for _ in range(3)]
    for i in range(int(2 * half / width)):
        x = -half + (i + 0.5) * width
        cut = -half + ((i * 1471) % 4000) + 1000
        for k, (a, b) in enumerate(((-half, cut), (cut, half))):
            bmesh.ops.create_cube(tones[(i * 7 + k * 3) % 3], size=1.0,
                                  matrix=T(x, (a + b) / 2, -9) @ Matrix.Diagonal((width - 3, b - a - 3, 18, 1)))
    objs = []
    for t, (bm, colour) in enumerate(zip(tones, ((0.55, 0.38, 0.24), (0.50, 0.34, 0.21), (0.60, 0.43, 0.28)))):
        o = obj_from_bm("floor_%d" % t, bm)
        o.data.materials.append(material("oak floor %d" % t, colour, 0.55))
        objs.append(o)
    wall_h, th = 2700.0, 120.0
    walls = box(2 * half, th, wall_h, (0, half + th / 2, wall_h / 2))
    bmesh.ops.create_cube(walls, size=1.0, matrix=T(-half - th / 2, 0, wall_h / 2) @ Matrix.Diagonal((th, 2 * half + 2 * th, wall_h, 1)))
    w = obj_from_bm("walls", walls)
    w.data.materials.append(material("plaster", (0.80, 0.76, 0.68), 0.9))
    sk = box(2 * half, 16, 110, (0, half - 8, 55))
    bmesh.ops.create_cube(sk, size=1.0, matrix=T(-half + 8, 0, 55) @ Matrix.Diagonal((16, 2 * half, 110, 1)))
    s = obj_from_bm("skirting", sk)
    s.data.materials.append(material("painted skirting", (0.92, 0.90, 0.85), 0.4))
    objs += [w, s]
    for o in objs:
        finish(o)
    return objs


# --------------------------------------------------------------------------- the scene

def scene_text():
    """make_chess.py's scene, pointed at these models."""
    text = mc.scene_text().replace("model = chess/", "model = chess_blender/")
    forma = text[:text.index("Units are metres.")]
    assert "Forma" in forma
    return text.replace(forma, """# A game of chess in progress, on a table. The pieces, board and table were
# modelled with Blender by tools/chess/make_chess_blender.py, to the design of
# make_chess.py (scenes/chess.scene is the same scene with Forma's models).
# The script also wrote this file: change it rather than this. The pieces stand
# in the board's space, so moving or turning the board takes them along. """)


# --------------------------------------------------------------------------- main

def main():
    global OUT
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description="Models make_chess.py's chess set with Blender.")
    parser.add_argument("--out", default=os.path.join(ROOT, "scenes", "chess_blender"))
    parser.add_argument("--scene", metavar="FILE")
    parser.add_argument("names", nargs="*")
    args = parser.parse_args(argv)
    if args.scene:
        with open(args.scene, "w") as f:
            f.write(scene_text())
        print("Wrote", args.scene)
        if not args.names:
            return
    everything = list(PIECES) + ["board", "table", "room"]
    for name in args.names:
        if name not in everything:
            sys.exit("Unknown model %s (one of %s)" % (name, ", ".join(everything)))
    OUT = args.out
    os.makedirs(OUT, exist_ok=True)
    print("Modelling with Blender into %s:" % OUT)
    start = time.time()
    for name in args.names or everything:
        t0 = time.time()
        if name in PIECES:
            for colour, (mat_name, srgb, rough) in COLOURS.items():
                clear()
                o = PIECES[name]()
                o.name = "%s_%s" % (colour, name)
                o.data.materials.append(material(mat_name, srgb, rough))
                finish(o)
                export(o.name, [o])
        else:
            clear()
            export(name, {"board": board, "table": table, "room": room}[name]())
        print("  %s (%.2f s)" % (name, time.time() - t0))
    print("Done in %.1f s" % (time.time() - start))


if __name__ == "__main__":  # (tools/playground/make_playground.py imports the helpers)
    main()
