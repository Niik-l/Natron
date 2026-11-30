"""Generate the local USD smoke-test corpus for ReadGeo.

The generated .usd/.usda/.usdc/.usdz assets are deliberately NOT tracked
(GeoIO test assets live under a gitignored directory).  This script and the
manifest it writes are tracked so the corpus is reproducible.

Usage (Blender 4.x / 5.x):

    blender -b --factory-startup --python make_usd_samples.py -- [outdir]

Default outdir: <Natron repo>/tools/geoio-tests/assets
"""

import bpy
import json
import os
import sys

DEFAULT_OUT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "geoio-tests", "assets")
)


def out_dir():
    argv = sys.argv
    if "--" in argv:
        rest = argv[argv.index("--") + 1 :]
        if rest:
            return os.path.abspath(rest[0])
    return DEFAULT_OUT


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def make_material(name, base, roughness=0.4):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    if bsdf is not None:
        bsdf.inputs["Base Color"].default_value = (
            base[0],
            base[1],
            base[2],
            1.0,
        )
        bsdf.inputs["Roughness"].default_value = roughness
        bsdf.inputs["Metallic"].default_value = 0.0
    return mat


def add_cube(name, size, location, material=None, parent=None):
    bpy.ops.mesh.primitive_cube_add(size=size, location=location)
    obj = bpy.context.active_object
    obj.name = name
    if material is not None:
        obj.data.materials.append(material)
    if parent is not None:
        # Re-express the world location as a local offset under the parent.
        world = obj.location.copy()
        obj.parent = parent
        obj.matrix_parent_inverse.identity()
        obj.location = world
    return obj


def add_empty(name, location, parent=None):
    obj = bpy.data.objects.new(name, None)
    bpy.context.scene.collection.objects.link(obj)
    obj.location = location
    if parent is not None:
        obj.parent = parent
        obj.matrix_parent_inverse.identity()
    return obj


def mesh_stats(objs):
    verts = 0
    faces = 0
    for obj in objs:
        if obj.type != "MESH":
            continue
        verts += len(obj.data.vertices)
        faces += len(obj.data.polygons)
    return verts, faces


def export(path, objs):
    if os.path.isfile(path):
        os.remove(path)
    bpy.ops.wm.usd_export(filepath=path)
    verts, faces = mesh_stats(objs)
    return {
        "file": os.path.basename(path),
        "verts": verts,
        "faces": faces,
        "parts": sum(1 for o in objs if o.type == "MESH"),
    }


def make_single_cube(out, fmt_exts):
    reset_scene()
    mat = make_material("RedMat", (0.8, 0.2, 0.1), 0.35)
    cube = add_cube("TestCube", 2.0, (0.0, 1.5, 0.0), mat)
    entries = []
    for ext in fmt_exts:
        entries.append(export(os.path.join(out, "usd_cube" + ext), [cube]))
    return entries


def make_zup_cube(out):
    # Blender exports upAxis="Z"; the cube is lifted along +Z so ReadGeo's
    # Z-up -> Y-up root conversion is exercised by renders.
    reset_scene()
    mat = make_material("GreenMat", (0.2, 0.8, 0.1), 0.4)
    cube = add_cube("ZupCube", 2.0, (0.0, 0.0, 1.5), mat)
    return [export(os.path.join(out, "usd_zup_cube.usda"), [cube])]


def make_nested(out):
    reset_scene()
    red = make_material("RedMat", (0.8, 0.2, 0.1), 0.35)
    blue = make_material("BlueMat", (0.1, 0.2, 0.8), 0.5)

    root = add_empty("Root", (0.0, 0.0, 0.0))
    left = add_empty("Left", (-2.5, 0.0, 0.0), root)
    right = add_empty("Right", (2.5, 0.0, 0.0), root)
    left_cube = add_cube("LeftCube", 1.5, (0.0, 0.0, 0.0), red, left)
    right_cube = add_cube("RightCube", 1.5, (0.0, 0.0, 0.0), blue, right)
    objs = [left_cube, right_cube]
    return [export(os.path.join(out, "usd_nested.usda"), objs)]


def make_no_material(out):
    reset_scene()
    cube = add_cube("PlainCube", 1.5, (0.0, 1.0, 0.0), None)
    return [export(os.path.join(out, "usd_nomat.usda"), [cube])]


def main():
    out = out_dir()
    os.makedirs(out, exist_ok=True)

    manifest = {
        "generator": "make_usd_samples.py",
        "blender": bpy.app.version_string,
        "assets": [],
    }
    manifest["assets"].extend(make_single_cube(out, (".usda", ".usdc", ".usdz")))
    manifest["assets"].extend(make_zup_cube(out))
    manifest["assets"].extend(make_nested(out))
    manifest["assets"].extend(make_no_material(out))

    # A .usd alias of the ASCII cube (same payload, extension-only variant).
    src = os.path.join(out, "usd_cube.usda")
    dst = os.path.join(out, "usd_cube.usd")
    if os.path.isfile(src):
        with open(src, "rb") as f:
            data = f.read()
        with open(dst, "wb") as f:
            f.write(data)
        manifest["assets"].append(
            {
                "file": os.path.basename(dst),
                "verts": 8,
                "faces": 6,
                "parts": 1,
            }
        )

    path = os.path.join(out, "usd_manifest.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    print("USD_SAMPLES", path, len(manifest["assets"]))


if __name__ == "__main__":
    main()
