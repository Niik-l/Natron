#!/usr/bin/env python3
"""usdhelper -- OpenUSD (pxr) -> Natron neutral geometry archive.

This is the out-of-process OpenUSD importer for Natron's ReadGeo. It opens a
USD stage, composes references/payloads/variants, samples the requested time,
and writes a self-contained "neutral archive" that Natron reads into its
GeoArchiveResult contract:

    <magic "USDARC1\n"> <uint64 jsonLength LE> <manifest JSON> <buffers>

No pxr is ever linked into Natron. The helper is meant to run under either
Blender's bundled Python (development) or a Python interpreter with the
`usd-core` wheel installed (shipped with Natron).

Not implemented yet (see Natron/Engine/Dev/OPENUSD-SCOPE.md): animation
samplers (this emits a static sample at the chosen time), UsdSkel skinning
(rest pose only), deeper UsdShade graphs. Curves are tessellated to tubes.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
import time

try:
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade
except Exception as exc:  # pragma: no cover - environment error
    sys.stderr.write("usdhelper: cannot import pxr: %s\n" % exc)
    raise

MAGIC = b"USDARC1\n"
ARCHIVE_VERSION = 1
HELPER_VERSION = "0.1.0"

TYPE_FMT = {"f32": "f", "i32": "i", "u32": "I", "f64": "d"}
TYPE_NAME = {"f": "f32", "i": "i32", "I": "u32", "d": "f64"}


# --------------------------------------------------------------------------- #
# buffer writer
# --------------------------------------------------------------------------- #
class Buffers:
    def __init__(self) -> None:
        self.data = bytearray()

    def add(self, values, fmt: str):
        if values is None:
            return None
        values = list(values)
        if not values:
            return {"offset": 0, "count": 0, "type": TYPE_NAME[fmt]}
        off = len(self.data)
        self.data += struct.pack("<%d%s" % (len(values), fmt), *values)
        return {"offset": off, "count": len(values), "type": TYPE_NAME[fmt]}

    def add_f32(self, values):
        return self.add([float(v) for v in values], "f") if values is not None else None

    def add_i32(self, values):
        return self.add([int(v) for v in values], "i") if values is not None else None

    def add_u32(self, values):
        return self.add([int(v) for v in values], "I") if values is not None else None

    def size(self) -> int:
        return len(self.data)


# --------------------------------------------------------------------------- #
# math helpers
# --------------------------------------------------------------------------- #
def mat_colmajor(gf) -> list:
    """Gf.Matrix4d (USD row-vector) -> Natron column-major (column-vector).

    Row-major flattening of the USD matrix puts translation at indices 12..14,
    which is exactly Natron's column-major storage."""
    return [float(gf[i][j]) for i in range(4) for j in range(4)]


def identity() -> list:
    return [1.0 if i % 5 == 0 else 0.0 for i in range(16)]


def root_matrix(up_axis: str, meters_per_unit: float) -> list:
    s = float(meters_per_unit) if meters_per_unit and meters_per_unit > 1e-12 else 1.0
    if str(up_axis).upper() == "Z":
        # (x, y, z) -> (x, z, -y), scaled.
        return [s, 0.0, 0.0, 0.0,
                0.0, 0.0, -s, 0.0,
                0.0, s, 0.0, 0.0,
                0.0, 0.0, 0.0, 1.0]
    return [s, 0.0, 0.0, 0.0,
            0.0, s, 0.0, 0.0,
            0.0, 0.0, s, 0.0,
            0.0, 0.0, 0.0, 1.0]


def to_float3(v, default):
    if v is None:
        return list(default)
    try:
        return [float(v[0]), float(v[1]), float(v[2])]
    except Exception:
        pass
    try:
        return [float(v.r), float(v.g), float(v.b)]
    except Exception:
        pass
    return list(default)


def scalar(v, default):
    if v is None:
        return float(default)
    try:
        return float(v)
    except Exception:
        return float(default)


# --------------------------------------------------------------------------- #
# geometry
# --------------------------------------------------------------------------- #
def expand_primvar_values(values, interp: str, num_verts: int,
                          counts, indices, corner_total: int,
                          comps: int):
    """Expand a primvar's flattened values to a per-corner flat list."""
    if values is None:
        return None
    vals = list(values)
    n = len(vals)

    def comp(v):
        if comps == 1:
            return [float(v)]
        try:
            return [float(v[k]) for k in range(comps)]
        except Exception:
            pass
        try:
            return [float(v.r), float(v.g), float(v.b)][:comps]
        except Exception:
            pass
        try:
            return [float(v.s), float(v.t)][:comps]
        except Exception:
            return [float(vals[0][k]) for k in range(comps)]

    out = [0.0] * (corner_total * comps)
    if n == corner_total:
        for i in range(corner_total):
            c = comp(vals[i])
            for k in range(comps):
                out[i * comps + k] = c[k]
        return out
    if n == num_verts:
        for i in range(corner_total):
            vi = indices[i]
            if 0 <= vi < n:
                c = comp(vals[vi])
                for k in range(comps):
                    out[i * comps + k] = c[k]
        return out
    if n == len(counts):
        k = 0
        for f in range(len(counts)):
            c = counts[f]
            if c < 3:
                continue
            cc = comp(vals[f])
            for _ in range(c):
                for q in range(comps):
                    out[k * comps + q] = cc[q]
                k += 1
        return out
    if n >= 1:
        cc = comp(vals[0])
        for i in range(corner_total):
            for q in range(comps):
                out[i * comps + q] = cc[q]
    return out


def primvar_flat(prim, name, tc, comps):
    pv = UsdGeom.PrimvarsAPI(prim).GetPrimvar(name)
    if not pv:
        return None, None
    try:
        vals = pv.ComputeFlattened(tc)
    except Exception:
        try:
            vals = pv.Get(tc)
        except Exception:
            vals = None
    return vals, pv.GetInterpolation()


def build_mesh(prim, tc, buffers: Buffers, mat_index: int):
    mesh = UsdGeom.Mesh(prim)
    try:
        pts = mesh.GetPointsAttr().Get(tc)
        counts = mesh.GetFaceVertexCountsAttr().Get(tc)
        idx = mesh.GetFaceVertexIndicesAttr().Get(tc)
    except Exception:
        return None
    if not pts or not counts or not idx:
        return None

    num_verts = len(pts)
    counts = [int(c) for c in counts]
    idx = [int(i) for i in idx]
    corner_total = sum(c for c in counts if c >= 3)
    if corner_total == 0 or len(idx) < corner_total:
        return None

    verts = []
    for p in pts:
        verts.extend((float(p[0]), float(p[1]), float(p[2])))

    uv_vals, uv_interp = primvar_flat(prim, "st", tc, 2)
    corner_uv = expand_primvar_values(uv_vals, uv_interp, num_verts, counts, idx,
                                     corner_total, 2) if uv_vals is not None else None

    col_vals, col_interp = primvar_flat(prim, "displayColor", tc, 3)
    corner_col = expand_primvar_values(col_vals, col_interp, num_verts, counts, idx,
                                       corner_total, 3) if col_vals is not None else None

    # Left-handed authored -> flip winding (see WriteGeo conventions).
    left_handed = False
    try:
        left_handed = mesh.GetOrientationAttr().Get(tc) == UsdGeom.Tokens.leftHanded
    except Exception:
        pass

    face_counts = []
    face_indices = []
    uvs = []
    cols = []
    src = 0
    for f in range(len(counts)):
        c = counts[f]
        if c < 3:
            src += max(c, 0)
            continue
        corners = idx[src:src + c]
        if any((vi < 0 or vi >= num_verts) for vi in corners):
            src += c
            continue
        order = list(range(c))
        if left_handed:
            order.reverse()
        face_counts.append(c)
        for k in order:
            face_indices.append(corners[k])
            if corner_uv is not None:
                ci = (src + k) * 2
                uvs.extend((corner_uv[ci], corner_uv[ci + 1]))
            if corner_col is not None:
                ci = (src + k) * 3
                cols.extend((corner_col[ci], corner_col[ci + 1], corner_col[ci + 2]))
        src += c

    if not face_counts:
        return None

    md = {
        "material": int(mat_index),
        "skin": -1,
        "numVertices": num_verts,
        "numFaces": len(face_counts),
        "vertices": buffers.add_f32(verts),
        "faceIndices": buffers.add_i32(face_indices),
        "faceCounts": buffers.add_i32(face_counts),
        "hasUVs": corner_uv is not None,
        "texCoordComponents": 2 if corner_uv is not None else 0,
        "hasVertexColors": corner_col is not None,
        "vertexColorsAreMaterial": False,
    }
    if corner_uv is not None:
        md["uvs"] = buffers.add_f32(uvs)
    if corner_col is not None:
        md["vertexColors"] = buffers.add_f32(cols)
    return md


def tessellate_curves(prim, tc, buffers: Buffers, mat_index: int, widths_scale: float):
    """Approximate a curve prim as a 4-sided tube mesh (occlusion parity)."""
    curve = UsdGeom.Curves(prim)
    try:
        pts = curve.GetPointsAttr().Get(tc)
        counts = curve.GetCurveVertexCountsAttr().Get(tc)
    except Exception:
        return None
    if not pts or not counts:
        return None
    widths = None
    try:
        widths = curve.GetWidthsAttr().Get(tc)
    except Exception:
        pass
    widths_scale = widths_scale if widths_scale > 0 else 1.0

    P = [(float(p[0]), float(p[1]), float(p[2])) for p in pts]
    counts = [int(c) for c in counts]
    per_curve_width = widths is not None and len(widths) == len(counts)

    def radius_for(curve_idx, global_point_idx):
        if widths:
            if per_curve_width:
                wi = min(curve_idx, len(widths) - 1)
            else:
                wi = min(global_point_idx, len(widths) - 1)
            w = float(widths[wi])
            if w > 0:
                return w * 0.5 * widths_scale
        return 0.01 * widths_scale

    verts, face_indices, face_counts = [], [], []
    cursor, sides = 0, 4
    for ci, cnt in enumerate(counts):
        if cnt < 2 or cursor + cnt > len(P):
            cursor += max(cnt, 0)
            continue
        point_base = cursor
        poly = P[cursor:cursor + cnt]
        cursor += cnt
        rings = []
        for pi, pt in enumerate(poly):
            if pi + 1 < len(poly):
                d = (poly[pi + 1][0] - pt[0], poly[pi + 1][1] - pt[1], poly[pi + 1][2] - pt[2])
            else:
                d = (pt[0] - poly[pi - 1][0], pt[1] - poly[pi - 1][1], pt[2] - poly[pi - 1][2])
            ln = math.sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) or 1.0
            d = (d[0] / ln, d[1] / ln, d[2] / ln)
            # stable-ish perpendicular frame
            up = (0.0, 1.0, 0.0) if abs(d[1]) < 0.9 else (1.0, 0.0, 0.0)
            a = (d[1] * up[2] - d[2] * up[1], d[2] * up[0] - d[0] * up[2], d[0] * up[1] - d[1] * up[0])
            al = math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) or 1.0
            a = (a[0] / al, a[1] / al, a[2] / al)
            b = (d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0])
            r = radius_for(ci, point_base + pi)
            ring = []
            for s in range(sides):
                ang = 2.0 * math.pi * s / sides
                ring.append((pt[0] + r * (math.cos(ang) * a[0] + math.sin(ang) * b[0]),
                             pt[1] + r * (math.cos(ang) * a[1] + math.sin(ang) * b[1]),
                             pt[2] + r * (math.cos(ang) * a[2] + math.sin(ang) * b[2])))
            rings.append(ring)
        base = len(verts) // 3
        for ring in rings:
            for v in ring:
                verts.extend(v)
        for ri in range(len(rings) - 1):
            for s in range(sides):
                s2 = (s + 1) % sides
                a0 = base + ri * sides + s
                a1 = base + ri * sides + s2
                b0 = base + (ri + 1) * sides + s
                b1 = base + (ri + 1) * sides + s2
                face_indices.extend((a0, a1, b1, b0))
                face_counts.append(4)
    if not face_counts:
        return None
    return {
        "material": int(mat_index),
        "skin": -1,
        "numVertices": len(verts) // 3,
        "numFaces": len(face_counts),
        "vertices": buffers.add_f32(verts),
        "faceIndices": buffers.add_i32(face_indices),
        "faceCounts": buffers.add_i32(face_counts),
        "hasUVs": False,
        "texCoordComponents": 0,
        "hasVertexColors": False,
        "vertexColorsAreMaterial": False,
    }


# --------------------------------------------------------------------------- #
# materials
# --------------------------------------------------------------------------- #
def resolve_asset(path, base_dir):
    if not path:
        return ""
    p = str(path)
    if os.path.isabs(p):
        return os.path.normpath(p).replace("\\", "/")
    return os.path.normpath(os.path.join(base_dir, p)).replace("\\", "/")


def connected_shader(inp):
    try:
        src = inp.GetConnectedSource()
    except Exception:
        return None, None
    if not src:
        return None, None
    shader, output, _typ = src
    return shader, output


def map_path_from_input(inp, base_dir):
    """If an input is connected to a UsdUVTexture, return (file, channel)."""
    shader, output = connected_shader(inp)
    if not shader:
        return None, None
    try:
        sid = shader.GetIdAttr().Get()
    except Exception:
        sid = None
    if sid != "UsdUVTexture":
        return None, None
    f = None
    try:
        f = shader.GetInput("file").Get()
    except Exception:
        f = None
    if f is None:
        return None, None
    if isinstance(f, Sdf.AssetPath):
        f = f.path
    channel = None
    if output in ("r", "g", "b", "a"):
        channel = "rgba".index(output)
    return resolve_asset(f, base_dir), channel


def material_for(prim, tc, base_dir, mat_by_path, materials):
    try:
        mat, _rel = UsdShade.MaterialBindingAPI(prim).ComputeBoundMaterial()
    except Exception:
        mat = None
    if not mat:
        return -1
    key = str(mat.GetPath())
    if key in mat_by_path:
        return mat_by_path[key]

    m = {
        "present": True,
        "name": mat.GetPrim().GetName(),
        "baseColor": [0.8, 0.8, 0.8],
        "roughness": 0.5,
        "metallic": 0.0,
        "specular": 0.5,
        "emission": [1.0, 1.0, 1.0],
        "emissionStrength": 0.0,
        "transmission": 0.0,
        "ior": 1.45,
        "opacity": 1.0,
        "textureUsesAlpha": False,
        "baseColorFromVertexColor": False,
        "roughnessMapChannel": 1,
        "metallicMapChannel": 2,
        "ormMetallicEnabled": True,
    }
    try:
        shader, _sn, _st = mat.ComputeSurfaceSource()
    except Exception:
        shader = None
    if shader:
        def inp(name):
            try:
                return shader.GetInput(name)
            except Exception:
                return None

        d = inp("diffuseColor")
        if d is not None:
            shader_src, output = connected_shader(d)
            if shader_src is not None:
                sid = None
                try:
                    sid = shader_src.GetIdAttr().Get()
                except Exception:
                    pass
                if sid == "UsdPrimvarReader_float3":
                    varname = None
                    try:
                        varname = shader_src.GetInput("varname").Get()
                    except Exception:
                        pass
                    if str(varname) == "displayColor":
                        m["baseColorFromVertexColor"] = True
                        m["baseColor"] = [1.0, 1.0, 1.0]
                else:
                    path, _ch = map_path_from_input(d, base_dir)
                    if path:
                        m["diffuseMapPath"] = path
                        m["baseColor"] = [1.0, 1.0, 1.0]
            else:
                m["baseColor"] = to_float3(d.Get(tc), m["baseColor"])

        r = inp("roughness")
        if r is not None:
            path, ch = map_path_from_input(r, base_dir)
            if path:
                m["metallicRoughnessMapPath"] = path
                m["roughnessMapChannel"] = ch if ch is not None else 1
            else:
                m["roughness"] = scalar(r.Get(tc), m["roughness"])

        me = inp("metallic")
        if me is not None:
            path, ch = map_path_from_input(me, base_dir)
            if path:
                m["metallicRoughnessMapPath"] = path
                m["metallicMapChannel"] = ch if ch is not None else 2
            else:
                m["metallic"] = scalar(me.Get(tc), m["metallic"])

        sp = inp("specular")
        if sp is not None:
            m["specular"] = scalar(sp.Get(tc), m["specular"])
        io = inp("ior")
        if io is not None:
            m["ior"] = scalar(io.Get(tc), m["ior"])
        op = inp("opacity")
        if op is not None:
            path, _ch = map_path_from_input(op, base_dir)
            if path:
                m["opacityMapPath"] = path
            else:
                m["opacity"] = scalar(op.Get(tc), m["opacity"])
        em = inp("emissiveColor")
        if em is not None:
            m["emission"] = to_float3(em.Get(tc), m["emission"])
            if any(c > 0.0 for c in m["emission"]):
                m["emissionStrength"] = 1.0
        nrm = inp("normal")
        if nrm is not None:
            path, _ch = map_path_from_input(nrm, base_dir)
            if path:
                m["normalMapPath"] = path

    idx = len(materials)
    materials.append(m)
    mat_by_path[key] = idx
    return idx


# --------------------------------------------------------------------------- #
# walker
# --------------------------------------------------------------------------- #
class Emitter:
    def __init__(self, stage, tc, base_dir, buffers):
        self.stage = stage
        self.tc = tc
        self.base_dir = base_dir
        self.buffers = buffers
        self.nodes = []
        self.meshes = []
        self.materials = []
        self.mat_by_path = {}
        self.instancers = []
        self.scene_objects = []
        self._geo_cache = {}

    # --- geometry presence ------------------------------------------------
    def subtree_has_geo(self, prim):
        path = str(prim.GetPath())
        if path in self._geo_cache:
            return self._geo_cache[path]
        has = prim.IsA(UsdGeom.Mesh) or prim.IsA(UsdGeom.PointInstancer) or \
            prim.IsA(UsdGeom.BasisCurves) or prim.IsA(UsdGeom.NurbsCurves)
        if not has:
            for c in prim.GetChildren():
                if self.subtree_has_geo(c):
                    has = True
                    break
        self._geo_cache[path] = has
        return has

    def local_matrix(self, prim):
        try:
            x = UsdGeom.Xformable(prim)
            if x:
                return mat_colmajor(x.GetLocalTransformation(self.tc))
        except Exception:
            pass
        return identity()

    def add_node(self, prim, parent, is_mesh=False, mesh_index=-1,
                 is_instancer=False, instancer_index=-1, role=""):
        path = str(prim.GetPath())
        node = {
            "path": path,
            "name": prim.GetName(),
            "parent": int(parent),
            "isMesh": bool(is_mesh),
            "meshIndex": int(mesh_index),
            "isInstancer": bool(is_instancer),
            "instancerIndex": int(instancer_index),
            "role": role,
            "hasTrs": False,
            "matrix": self.local_matrix(prim),
            "chanTr": -1, "chanRot": -1, "chanSc": -1, "chanWeights": -1,
        }
        self.nodes.append(node)
        return len(self.nodes) - 1

    # --- instancer ---------------------------------------------------------
    def emit_point_instancer(self, prim, parent):
        try:
            pi = UsdGeom.PointInstancer(prim)
            targets = list(pi.GetPrototypesRel().GetTargets())
        except Exception:
            targets = []
        if not targets:
            return -1
        node_idx = self.add_node(prim, parent, is_instancer=True,
                                 instancer_index=len(self.instancers))
        protos = []
        proto_roots = set()
        for target in targets:
            pprim = self.stage.GetPrimAtPath(target)
            if not pprim:
                continue
            proto_roots.add(str(pprim.GetPath()))
            mesh_indices = self.collect_prototype_meshes(pprim)
            protos.append(mesh_indices)
        if not protos:
            return -1
        try:
            xforms = pi.ComputeInstanceTransformsAtTime(
                self.tc, self.tc, UsdGeom.PointInstancer.ExcludeProtoXform)
        except Exception:
            xforms = []
        try:
            proto_indices = list(pi.GetProtoIndicesAttr().Get(self.tc) or [])
        except Exception:
            proto_indices = []
        # group instance transforms by prototype index
        groups = [[] for _ in protos]
        for i, m in enumerate(xforms):
            if i >= len(proto_indices):
                break
            pi_idx = int(proto_indices[i])
            if 0 <= pi_idx < len(groups):
                groups[pi_idx].extend(mat_colmajor(m))
        proto_records = []
        for gi, idxs in enumerate(protos):
            entry = {"meshIndices": idxs}
            if groups[gi]:
                entry["transforms"] = self.buffers.add_f32(groups[gi])
            proto_records.append(entry)
        self.instancers.append({
            "name": prim.GetName(),
            "path": str(prim.GetPath()),
            "prototypes": proto_records,
        })
        self._prototype_roots = getattr(self, "_prototype_roots", set()) | proto_roots
        return node_idx

    def collect_prototype_meshes(self, proto_prim):
        """Bake the prototype subtree (relative to the instancer) into meshes."""
        indices = []

        def recurse(prim, acc):
            m = identity()
            try:
                x = UsdGeom.Xformable(prim)
                if x:
                    m = mat_colmajor(x.GetLocalTransformation(self.tc))
            except Exception:
                pass
            # acc = acc * m (column-major)
            combined = [0.0] * 16
            for row in range(4):
                for col in range(4):
                    s = 0.0
                    for k in range(4):
                        s += acc[k * 4 + row] * m[col * 4 + k]
                    combined[col * 4 + row] = s
            if prim.IsA(UsdGeom.Mesh):
                mi = self.emit_mesh(prim, combined)
                if mi >= 0:
                    indices.append(mi)
            for c in prim.GetChildren():
                recurse(c, combined)

        recurse(proto_prim, identity())
        return indices

    def emit_mesh(self, prim, bake_matrix=None):
        mat_index = material_for(prim, self.tc, self.base_dir,
                                 self.mat_by_path, self.materials)
        md = build_mesh(prim, self.tc, self.buffers, mat_index)
        if md is None:
            return -1
        if bake_matrix is not None and any(abs(bake_matrix[i] - identity()[i]) > 1e-12
                                           for i in range(16)):
            # bake into a fresh copy of the vertices
            desc = md["vertices"]
            raw = self.buffers.data[desc["offset"]:desc["offset"] + desc["count"] * 4]
            verts = list(struct.unpack("<%df" % desc["count"], raw))
            out = [0.0] * len(verts)
            for v in range(0, len(verts), 3):
                x, y, z = verts[v], verts[v + 1], verts[v + 2]
                out[v] = bake_matrix[0] * x + bake_matrix[4] * y + bake_matrix[8] * z + bake_matrix[12]
                out[v + 1] = bake_matrix[1] * x + bake_matrix[5] * y + bake_matrix[9] * z + bake_matrix[13]
                out[v + 2] = bake_matrix[2] * x + bake_matrix[6] * y + bake_matrix[10] * z + bake_matrix[14]
            md["vertices"] = self.buffers.add_f32(out)
        self.meshes.append(md)
        return len(self.meshes) - 1

    # --- scene objects -----------------------------------------------------
    def collect_scene_objects(self, prim):
        try:
            t = prim.GetTypeName()
        except Exception:
            t = ""
        if t in ("Camera",) or (t and (t.endswith("Light") or t in ("DomeLight",))):
            self.scene_objects.append({
                "path": str(prim.GetPath()),
                "name": prim.GetName(),
                "type": t,
            })
        for c in prim.GetChildren():
            self.collect_scene_objects(c)

    # --- traversal ---------------------------------------------------------
    def walk(self, prim, parent):
        path = str(prim.GetPath())
        if path in getattr(self, "_prototype_roots", set()):
            return
        if not self.subtree_has_geo(prim):
            return
        if prim.IsA(UsdGeom.PointInstancer):
            self.emit_point_instancer(prim, parent)
            return
        if prim.IsA(UsdGeom.Mesh):
            mat_index = material_for(prim, self.tc, self.base_dir,
                                     self.mat_by_path, self.materials)
            mi = self.emit_mesh(prim)
            if mi < 0:
                return
            node_idx = self.add_node(prim, parent, is_mesh=True, mesh_index=mi)
            for c in prim.GetChildren():
                self.walk(c, node_idx)
            return
        if prim.IsA(UsdGeom.BasisCurves) or prim.IsA(UsdGeom.NurbsCurves):
            mat_index = material_for(prim, self.tc, self.base_dir,
                                     self.mat_by_path, self.materials)
            md = tessellate_curves(prim, self.tc, self.buffers, mat_index, 1.0)
            if md is not None:
                self.meshes.append(md)
                mi = len(self.meshes) - 1
                node_idx = self.add_node(prim, parent, is_mesh=True, mesh_index=mi)
                for c in prim.GetChildren():
                    self.walk(c, node_idx)
            return
        node_idx = self.add_node(prim, parent)
        for c in prim.GetChildren():
            self.walk(c, node_idx)


# --------------------------------------------------------------------------- #
# main
# --------------------------------------------------------------------------- #
def emit_archive(inp, out, time_code=None, widths_scale=1.0):
    stage = Usd.Stage.Open(inp, Usd.Stage.LoadAll)
    if stage is None:
        raise RuntimeError("could not open %s" % inp)

    # Deinstance `instanceable` references so their geometry is reachable.
    try:
        inst = [p for p in stage.Traverse() if p.IsInstanceable()]
        for p in inst:
            p.SetInstanceable(False)
    except Exception:
        pass

    if time_code is None:
        if stage.HasAuthoredTimeCodeRange():
            tc = Usd.TimeCode(stage.GetStartTimeCode())
        else:
            tc = Usd.TimeCode.Default()
    else:
        tc = Usd.TimeCode(float(time_code))

    up = "Y"
    try:
        up = UsdGeom.GetStageUpAxis(stage)
    except Exception:
        pass
    mpu = 1.0
    try:
        mpu = UsdGeom.GetStageMetersPerUnit(stage)
    except Exception:
        pass

    base_dir = os.path.dirname(os.path.abspath(inp))
    buffers = Buffers()
    em = Emitter(stage, tc, base_dir, buffers)

    # Editable prototype root set gets filled as instancers are visited; a
    # pre-pass collects them so the main walk skips them.
    proto_roots = set()
    for p in stage.Traverse():
        if p.IsA(UsdGeom.PointInstancer):
            try:
                for t in UsdGeom.PointInstancer(p).GetPrototypesRel().GetTargets():
                    pp = stage.GetPrimAtPath(t)
                    if pp:
                        proto_roots.add(str(pp.GetPath()))
            except Exception:
                pass
    em._prototype_roots = proto_roots

    for root in stage.GetPseudoRoot().GetChildren():
        em.walk(root, -1)
    for root in stage.GetPseudoRoot().GetChildren():
        em.collect_scene_objects(root)

    tps = 24.0
    try:
        if stage.GetTimeCodesPerSecond():
            tps = float(stage.GetTimeCodesPerSecond())
    except Exception:
        pass

    manifest = {
        "format": "natron-geoarchive",
        "version": ARCHIVE_VERSION,
        "generator": {"name": "usdhelper", "version": HELPER_VERSION,
                      "usd": ".".join(str(x) for x in Usd.GetVersion())},
        "source": os.path.abspath(inp).replace("\\", "/"),
        "upAxis": str(up),
        "metersPerUnit": float(mpu),
        "timeCodeUsed": float(tc.GetValue()) if tc.IsNumeric() else None,
        "timeCodesPerSecond": tps,
        "rootMatrix": root_matrix(up, mpu),
        "animTimeBegin": 0.0,
        "animTimeEnd": 0.0,
        "reverseWinding": False,
        "nodes": em.nodes,
        "meshes": em.meshes,
        "materials": em.materials,
        "instancers": em.instancers,
        "sceneObjects": em.scene_objects,
    }
    blob = json.dumps(manifest, separators=(",", ":")).encode("utf-8")
    with open(out, "wb") as fh:
        fh.write(MAGIC)
        fh.write(struct.pack("<Q", len(blob)))
        fh.write(blob)
        fh.write(buffers.data)

    return {
        "nodes": len(em.nodes),
        "meshes": len(em.meshes),
        "materials": len(em.materials),
        "instancers": len(em.instancers),
        "instances": sum(
            (p.get("transforms", {}) or {}).get("count", 0) // 16
            for i in em.instancers for p in i["prototypes"]),
        "buffers": buffers.size(),
        "json": len(blob),
        "timeCode": manifest["timeCodeUsed"],
        "upAxis": manifest["upAxis"],
        "metersPerUnit": manifest["metersPerUnit"],
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description="OpenUSD -> Natron neutral archive")
    ap.add_argument("--input", required=True, help="source .usd/.usda/.usdc/.usdz")
    ap.add_argument("--out", required=True, help="output .usdarc file")
    ap.add_argument("--time", type=float, default=None,
                    help="time code to sample (default: authored start / default)")
    ap.add_argument("--widths-scale", type=float, default=1.0,
                    help="curve radius scale")
    ap.add_argument("--report", default=None, help="write a JSON report here")
    ap.add_argument("--version", action="store_true", help="print versions and exit")
    args = ap.parse_args(argv)

    if args.version:
        print("usdhelper %s  usd %s" % (HELPER_VERSION,
              ".".join(str(x) for x in Usd.GetVersion())))
        return 0

    t0 = time.time()
    try:
        stats = emit_archive(args.input, args.out, args.time, args.widths_scale)
    except Exception as exc:
        sys.stderr.write("usdhelper: FAILED %s: %s\n" % (args.input, exc))
        return 1
    stats["seconds"] = round(time.time() - t0, 3)
    sys.stderr.write("usdhelper: %s -> %s  %s\n" % (args.input, args.out,
                     json.dumps(stats, sort_keys=True)))
    if args.report:
        with open(args.report, "w", encoding="utf-8") as fh:
            json.dump(stats, fh, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())


