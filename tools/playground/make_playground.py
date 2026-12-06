"""A playground level to walk a character through, modelled with Blender.

    blender -b --factory-startup --python tools/playground/make_playground.py [-- --out FILE]

Writes scenes/playground/level.glb, which scenes/playground.scene uses as its
level (the Fox walks it). It's small and self-made, so it's committed and the
APK carries it: on a phone there's a level to play in without downloading one.

Everything is a box or a few, in plain colours, laid out to try each thing the
character's collision does (README, "Levels"):

- stairs up to a deck (steps lower than the character's step height), next to
  a step too high to climb;
- a gentle ramp it walks up and a steep one it slides down;
- crates to jump onto;
- two arches: one it fits under, one too low;
- moving platforms, which the level's animations move and the engine turns
  into moving bodies: a platform sliding across a gap between two decks, a
  lift up to a tower, and a turntable;
- low walls round the edge, so it can't walk off.

Lengths are in metres, and positions are written in glTF's axes (Y up, the
character starting at +Z and looking towards -Z); `at` turns them into
Blender's (Z up). It reuses tools/chess/make_chess_blender.py's helpers,
including the steps that make the file the same bytes on every run.
"""
import argparse
import importlib.util
import math
import os
import sys

import bmesh
import bpy
from mathutils import Matrix

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
_spec = importlib.util.spec_from_file_location("make_chess_blender",
                                               os.path.join(ROOT, "tools", "chess", "make_chess_blender.py"))
cb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(cb)
cb.MM = 1.0  # cb.finish scales millimetres to metres; here it's metres already

FPS = 24


def at(x, y, z):
    """glTF axes (Y up, -Z ahead) to Blender's (Z up, +Y ahead)."""
    return (x, -z, y)


def boxes(spec):
    """A bmesh of boxes, each ((x, y, z) centre, (width, height, depth)) in glTF axes."""
    bm = bmesh.new()
    for (x, y, z), (w, h, d) in spec:
        bmesh.ops.create_cube(bm, size=1.0, matrix=Matrix.Translation(at(x, y, z)) @ Matrix.Diagonal((w, d, h, 1)))
    return bm


def solid(name, bm, colour, roughness=0.7):
    o = cb.obj_from_bm(name, bm)
    o.data.materials.append(cb.material(name, colour, roughness))
    cb.finish(o, smooth_angle=30)
    return o


def set_linear(o):
    """Linear in-betweens (Blender's default eases in and out)."""
    action = o.animation_data.action
    curves = getattr(action, "fcurves", None)
    if curves is None:  # Blender 4.4+: layered actions keep curves in channelbags
        curves = [c for layer in action.layers for strip in layer.strips for bag in strip.channelbags for c in bag.fcurves]
    for curve in curves:
        for k in curve.keyframe_points:
            k.interpolation = "LINEAR"


def build():
    cb.clear()
    for a in list(bpy.data.actions):
        bpy.data.actions.remove(a)
    objs = []
    half = 12.0  # the playground is 24 m square

    # The ground: 2 m tiles in two greens, so movement shows.
    for k, colour in enumerate(((0.42, 0.56, 0.32), (0.36, 0.50, 0.27))):
        tiles = [((x + 1.0, -0.1, z + 1.0), (2.0, 0.2, 2.0))
                 for x in range(-12, 12, 2) for z in range(-12, 12, 2) if ((x + z) // 2) % 2 == k]
        objs.append(solid("ground %d" % k, boxes(tiles), colour, 0.9))
    # Low walls round the edge.
    t = 0.3
    objs.append(solid("walls", boxes([
        ((0, 0.4, -half - t / 2), (2 * half + 2 * t, 0.8, t)), ((0, 0.4, half + t / 2), (2 * half + 2 * t, 0.8, t)),
        ((-half - t / 2, 0.4, 0), (t, 0.8, 2 * half)), ((half + t / 2, 0.4, 0), (t, 0.8, 2 * half))]),
        (0.85, 0.82, 0.76)))

    # Stairs (0.15 m steps) up to deck A (1.2 m high), on the left; beside
    # them, a single step too high to climb (0.4 m).
    # Step i is a block 0.15 (i + 1) high, 0.35 deep, the last against the deck.
    stairs = [((-6.0, 0.075 * (i + 1), -1.2 - 0.35 * i - 0.175), (2.0, 0.15 * (i + 1), 0.35)) for i in range(8)]
    objs.append(solid("stairs", boxes(stairs), (0.62, 0.62, 0.66)))
    objs.append(solid("high step", boxes([((-8.5, 0.2, -1.0), (2.0, 0.4, 2.0))]), (0.75, 0.35, 0.3)))
    # Decks A and B (1.2 m), with a gap between them the sliding platform
    # crosses, and the tower (2.5 m) the lift goes up to.
    objs.append(solid("decks", boxes([((-6.0, 0.6, -6.0), (4.0, 1.2, 4.0)), ((4.0, 0.6, -6.0), (4.0, 1.2, 4.0)),
                                      ((10.0, 1.25, -9.5), (3.0, 2.5, 4.0))]), (0.25, 0.45, 0.75), 0.6))
    # Ramps: one at 15 degrees up to a 1 m block, one at 50 (too steep).
    def ramp(x, z, length, angle, width=2.0, back=True):
        """A wedge rising towards -Z from (x, 0, z); without its back face
        when something stands against it there."""
        bm = bmesh.new()
        rise = length * math.tan(math.radians(angle))
        p = [at(x - width / 2, 0, z), at(x + width / 2, 0, z), at(x + width / 2, 0, z - length),
             at(x - width / 2, 0, z - length), at(x + width / 2, rise, z - length), at(x - width / 2, rise, z - length)]
        v = [bm.verts.new(q) for q in p]
        for f in ((0, 1, 2, 3), (0, 5, 4, 1), (0, 3, 5), (1, 4, 2)) + (((3, 2, 4, 5),) if back else ()):
            bm.faces.new([v[i] for i in f])
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        return bm, rise
    gentle, rise = ramp(5.0, 6.0, 3.73, 15.0, back=False)
    bmesh.ops.create_cube(gentle, size=1.0, matrix=Matrix.Translation(at(5.0, rise / 2, 6.0 - 3.73 - 1.0))
                          @ Matrix.Diagonal((2.0, 2.0, rise, 1)))
    objs.append(solid("gentle ramp", gentle, (0.55, 0.42, 0.70)))
    steep, rise = ramp(9.0, 6.0, 1.0, 50.0)
    objs.append(solid("steep ramp", steep, (0.75, 0.35, 0.3)))
    # Crates to jump onto: 0.3 m (a hop), and stacked to 0.6 (a hop, then another).
    objs.append(solid("crates", boxes([((-1.0, 0.15, 2.0), (0.6, 0.3, 0.6)), ((0.0, 0.15, 1.2), (0.6, 0.3, 0.6)),
                                       ((1.0, 0.3, 0.4), (0.6, 0.6, 0.6)), ((1.0, 0.15, 1.1), (0.6, 0.3, 0.6))]),
                      (0.62, 0.43, 0.25), 0.8))
    # Arches: one 0.9 m high (fits), one 0.45 m (too low).
    def arch(x, z, clear, width=1.6):
        return [((x - width / 2 - 0.15, (clear + 0.2) / 2, z), (0.3, clear + 0.2, 0.6)),
                ((x + width / 2 + 0.15, (clear + 0.2) / 2, z), (0.3, clear + 0.2, 0.6)),
                ((x, clear + 0.1, z), (width + 0.6, 0.2, 0.6))]
    objs.append(solid("arches", boxes(arch(-4.0, 9.0, 0.9) + arch(-1.0, 9.0, 0.45)), (0.85, 0.82, 0.76)))

    # The moving platforms: each its own object (a node in the glTF), moved
    # by its own animation.
    slider = solid("sliding platform", boxes([((0, -0.1, 0), (2.0, 0.2, 2.0))]), (0.95, 0.55, 0.15), 0.5)
    for x, ts in ((-3.0, 0.0), (-3.0, 1.5), (1.0, 4.5), (1.0, 6.0), (-3.0, 9.0)):
        slider.location = at(x, 1.2, -6.0)
        slider.keyframe_insert(data_path="location", frame=ts * FPS)
    lift = solid("lift", boxes([((0, -0.1, 0), (2.0, 0.2, 2.0))]), (0.95, 0.55, 0.15), 0.5)
    for y, ts in ((0.1, 0.0), (0.1, 2.0), (2.5, 5.0), (2.5, 7.0), (0.1, 10.0)):
        lift.location = at(7.5, y, -9.5)
        lift.keyframe_insert(data_path="location", frame=ts * FPS)
    turntable = bmesh.new()
    bmesh.ops.create_cone(turntable, cap_ends=True, segments=48, radius1=2.5, radius2=2.5, depth=0.12,
                          matrix=Matrix.Translation((0, 0, -0.06)))
    bmesh.ops.create_cube(turntable, size=1.0, matrix=Matrix.Translation((0, 1.8, 0.3)) @ Matrix.Diagonal((0.3, 0.3, 0.6, 1)))
    table = solid("turntable", turntable, (0.95, 0.80, 0.20), 0.5)
    for k in range(5):  # a key every quarter turn: two keys a full turn apart would be the same rotation
        table.location = at(-6.0, 0.12, 5.0)
        table.rotation_euler = (0.0, 0.0, -k * math.pi / 2)
        table.keyframe_insert(data_path="rotation_euler", frame=k * 3.0 * FPS)
        table.keyframe_insert(data_path="location", frame=k * 3.0 * FPS)
    for o in (slider, lift, table):
        set_linear(o)
    return objs + [slider, lift, table]


def main():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description="Models the playground level with Blender.")
    parser.add_argument("--out", default=os.path.join(ROOT, "scenes", "playground", "level.glb"))
    args = parser.parse_args(argv)
    bpy.context.scene.render.fps = FPS
    objs = build()
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    bpy.ops.object.select_all(action="DESELECT")
    for o in objs:
        o.select_set(True)
    bpy.ops.export_scene.gltf(filepath=args.out, export_format="GLB", use_selection=True, export_yup=True,
                              export_apply=True, export_materials="EXPORT", export_animations=True,
                              export_animation_mode="ACTIONS", export_force_sampling=True)
    cb.canonical_order(args.out)
    print("Wrote", args.out)


main()
