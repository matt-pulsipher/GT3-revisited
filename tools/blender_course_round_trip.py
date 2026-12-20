"""Opens a course .glb in Blender, optionally edits it, and exports it again with the settings
docs/formats/gltf.md "Through Blender" lists. For checking that a course comes back through Blender.

Usage (Blender runs the script; its own arguments follow "--"):

    blender -b --python tools/blender_course_round_trip.py -- <in.glb> <out.glb> [edit ...]

Edits (any number, in order):
    retype <object> <material> <new material>   the object's faces of <material> drawn with a copy of
                                                it named <new material> (custom properties kept), e.g.
                                                retype "segment 10" "surface grass" "surface gravel wet"
    raise <object> <metres>                     every vertex of the object moved up (Blender's +z)
    move <object> <dx> <dy> <dz>                the object moved (Blender's axes)

Then the custom properties ("gt3r") of the exported file are compared with the input's: the script
prints "EXTRAS SAME" or each object whose "gt3r" changed, and exits with status 1 when one came back
as text (Blender could not keep it as data). Edited objects are not compared.

Examples:
    gt3tool course-obj <iso> courses/US/trialmt out glb
    blender -b --python tools/blender_course_round_trip.py -- out/trialmt.glb same.glb
    gt3tool course-import <iso> same.glb trialmt_same
"""

import json
import struct
import sys

import bpy

# The export settings a course needs (docs/MODDING.md "Courses"): custom properties, the moving parts'
# second key frames (attributes), the vertex colors as they are, and the lines (walls, checkpoints, AI lines).
EXPORT = dict(
    export_format="GLB",
    export_extras=True,
    export_attributes=True,
    export_vertex_color="ACTIVE",
    use_mesh_edges=True,
)


def glb_json(path):
    with open(path, "rb") as f:
        d = f.read()
    n = struct.unpack_from("<I", d, 12)[0]
    return json.loads(d[20 : 20 + n])


def same(a, b):
    if isinstance(a, bool) or isinstance(b, bool):
        return type(a) is type(b) and a == b
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return float(a) == float(b)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(same(x, y) for x, y in zip(a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    return a == b


def compare_extras(src, dst, edited):
    a, b = glb_json(src), glb_json(dst)
    text = changed = 0
    for section in ("nodes", "materials", "meshes", "scenes"):
        got = {}
        for x in b.get(section, []):
            got.setdefault(x.get("name"), x.get("extras", {}).get("gt3r"))
        for x in a.get(section, []):
            name = x.get("name")
            want = x.get("extras", {}).get("gt3r")
            if want is None or name in edited:
                continue
            have = got.get(name)
            if isinstance(have, str) and not isinstance(want, str):
                print("EXTRAS AS TEXT", section, name)
                text += 1
            elif not same(want, have):
                print("EXTRAS CHANGED", section, name)
                changed += 1
    if not text and not changed:
        print("EXTRAS SAME")
    return text


def main():
    args = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    if len(args) < 2:
        print(__doc__)
        sys.exit(2)
    src, dst, edits = args[0], args[1], args[2:]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=src)
    edited = set()
    i = 0
    while i < len(edits):
        what = edits[i]
        if what == "retype":
            name, old, new = edits[i + 1 : i + 4]
            o = bpy.data.objects[name]
            m = bpy.data.materials[old]
            copy = m.copy()
            copy.name = new
            o.data.materials.append(copy)
            k, to = list(o.data.materials).index(m), len(o.data.materials) - 1
            n = 0
            for p in o.data.polygons:
                if p.material_index == k:
                    p.material_index = to
                    n += 1
            print("RETYPED", name, n, "faces to", copy.name)
            edited.add(name)
            i += 4
        elif what == "raise":
            name, by = edits[i + 1], float(edits[i + 2])
            o = bpy.data.objects[name]
            for v in o.data.vertices:
                v.co.z += by
            print("RAISED", name, len(o.data.vertices), "vertices by", by)
            edited.add(name)
            i += 3
        elif what == "move":
            name = edits[i + 1]
            d = [float(x) for x in edits[i + 2 : i + 5]]
            o = bpy.data.objects[name]
            for k in range(3):
                o.location[k] += d[k]
            print("MOVED", name, "to", tuple(o.location))
            edited.add(name)
            i += 5
        else:
            print("unknown edit", what)
            sys.exit(2)
    bpy.ops.export_scene.gltf(filepath=dst, **EXPORT)
    print("EXPORTED", dst)
    sys.exit(1 if compare_extras(src, dst, edited) else 0)


main()
