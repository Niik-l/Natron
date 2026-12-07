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
import array
import itertools
import json
import math
import os
import struct
import subprocess
import sys
import time


def _try_native(argv):
    if os.name != "nt":
        return None
    if any(a in ("--version", "--help", "-h") for a in argv):
        return None
    native = os.environ.get("NATRON_USD_HELPER_NATIVE", "")
    if not native:
        native = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "usdhelper_native.exe")
    if not os.path.isfile(native):
        return None
    env = dict(os.environ)
    base = os.path.dirname(os.path.abspath(native))
    pxr = os.path.join(base, "python", "Lib", "site-packages", "pxr")
    if os.path.isdir(pxr):
        env["PXR_PLUGINPATH_NAME"] = os.path.join(pxr, "pluginfo")
        env["PATH"] = pxr + os.pathsep + os.path.join(base, "python") + \
            os.pathsep + env.get("PATH", "")
    try:
        p = subprocess.run([native] + list(argv), stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE, env=env)
    except Exception:
        return None
    if p.returncode == 0:
        return 0
    if p.returncode not in (3,):
        msg = p.stderr.decode("utf-8", "replace") if p.stderr else ""
        if msg:
            sys.stderr.write(msg)
    return None


if __name__ == "__main__":
    _native_rc = _try_native(sys.argv[1:])
    if _native_rc is not None:
        sys.exit(_native_rc)


try:
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade
except Exception as exc:  # pragma: no cover - environment error
    sys.stderr.write("usdhelper: cannot import pxr: %s\n" % exc)
    raise

try:
    import numpy as np
except Exception:  # optional; only used to accelerate large meshes
    np = None

MAGIC = b"USDARC1\n"
ARCHIVE_VERSION = 1
HELPER_VERSION = "0.2.0"

TYPE_FMT = {"f32": "f", "i32": "i", "u32": "I", "f64": "d"}
TYPE_NAME = {"f": "f32", "i": "i32", "I": "u32", "d": "f64"}


# --------------------------------------------------------------------------- #
# buffer writer
# --------------------------------------------------------------------------- #
class Buffers:
    def __init__(self) -> None:
        # Chunk list instead of one growing bytearray: repeated ``data +=``
        # reallocates and copies hundreds of MB for a large scene (MooreLane:
        # ~0.9 GB, ~7 s of pure memcpy).  Each produced buffer is already a
        # contiguous bytes object, so keep it and stream the chunks out in
        # order.  Offsets are stable because they are assigned here.
        self.chunks = []
        self._size = 0

    def _append(self, blob: bytes) -> int:
        off = self._size
        self.chunks.append((off, blob))
        self._size += len(blob)
        return off

    def raw(self, offset: int, length: int) -> bytes:
        """Return bytes for a previously added descriptor (prototype baking)."""
        end = offset + length
        parts = []
        for off, blob in self.chunks:
            if off + len(blob) <= offset:
                continue
            if off >= end:
                break
            a = max(0, offset - off)
            b = min(len(blob), end - off)
            parts.append(blob[a:b])
        return b"".join(parts)

    def write_to(self, fh) -> None:
        for _, blob in self.chunks:
            fh.write(blob)

    def add(self, values, fmt: str):
        if values is None:
            return None
        if fmt not in TYPE_NAME:
            raise ValueError("unsupported buffer format %r" % (fmt,))
        # Never use struct.pack("<%df" % n, *values): for multi-million
        # vertex meshes that expands the array into one call argument per
        # element (hundreds of MB of temporaries and minutes of CPU). The
        # array module serializes the whole buffer in C.
        try:
            n = len(values)
        except TypeError:
            values = list(values)
            n = len(values)
        if n == 0:
            return {"offset": 0, "count": 0, "type": TYPE_NAME[fmt]}
        arr = array.array(fmt, values)
        if sys.byteorder != "little":
            arr.byteswap()
        off = self._append(arr.tobytes())
        return {"offset": off, "count": n, "type": TYPE_NAME[fmt]}

    def add_f32(self, values):
        return self.add(values, "f") if values is not None else None

    def add_i32(self, values):
        return self.add(values, "i") if values is not None else None

    def add_u32(self, values):
        return self.add(values, "I") if values is not None else None

    def add_vec3(self, values):
        """Flatten an iterable of Vec3-like objects and append as f32."""
        if values is None:
            return None
        arr = array.array("f", itertools.chain.from_iterable(values))
        if sys.byteorder != "little":
            arr.byteswap()
        if not arr:
            return {"offset": 0, "count": 0, "type": "f32"}
        off = self._append(arr.tobytes())
        return {"offset": off, "count": len(arr), "type": "f32"}

    def add_np_f32(self, arr):
        """Append a numpy array as little-endian f32 (zero-copy path)."""
        if arr is None:
            return None
        a = np.ascontiguousarray(arr, dtype="<f4")
        if a.size == 0:
            return {"offset": 0, "count": 0, "type": "f32"}
        off = self._append(a.tobytes())
        return {"offset": off, "count": int(a.size), "type": "f32"}

    def add_np_i32(self, arr):
        if arr is None:
            return None
        a = np.ascontiguousarray(arr, dtype="<i4")
        if a.size == 0:
            return {"offset": 0, "count": 0, "type": "i32"}
        off = self._append(a.tobytes())
        return {"offset": off, "count": int(a.size), "type": "i32"}

    def size(self) -> int:
        return self._size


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


def mat_mul(a, b) -> list:
    """Column-major 4x4 multiply: returns a * b."""
    out = [0.0] * 16
    for col in range(4):
        for row in range(4):
            s = 0.0
            for k in range(4):
                s += a[k * 4 + row] * b[col * 4 + k]
            out[col * 4 + row] = s
    return out


def attr_authored(attr, tc, default=None):
    """Sample an attribute at `tc`, but only when it has an authored opinion.

    Mirrors the tinyusdz leg's `usdStaticValue` (authored-only) semantics so the
    helper and the legacy reader produce identical camera/light knob values.
    """
    if attr is None:
        return default
    try:
        if not attr.IsAuthored():
            return default
    except Exception:
        pass
    try:
        v = attr.Get(tc)
    except Exception:
        return default
    return default if v is None else v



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
    """Expand a primvar's flattened values to a per-corner flat list.

    The common case is faceVarying data whose length already equals the corner
    count; flattening it with itertools is C-speed. The per-corner scalar loop
    this replaces dominated the helper's runtime on multi-million-vertex
    scenes (54M interpreted calls on MooreLane)."""
    if values is None:
        return None
    try:
        n = len(values)
    except TypeError:
        values = list(values)
        n = len(values)

    if n == 0:
        return [0.0] * (corner_total * comps)

    if n == corner_total:
        if comps == 1:
            return [float(v) for v in values]
        # Iterating pxr Vec2/Vec3 objects through itertools is very slow
        # (~15x slower than explicit component access); use a tight list comp.
        if comps == 2:
            return [x for v in values for x in (float(v[0]), float(v[1]))]
        if comps == 3:
            return [x for v in values
                    for x in (float(v[0]), float(v[1]), float(v[2]))]
        out = []
        for v in values:
            out.extend(float(v[k]) for k in range(comps))
        return out

    if n == num_verts:
        out = [0.0] * (corner_total * comps)
        if comps == 1:
            for i in range(corner_total):
                vi = indices[i]
                if 0 <= vi < n:
                    out[i] = float(values[vi])
            return out
        for i in range(corner_total):
            vi = indices[i]
            if 0 <= vi < n:
                v = values[vi]
                base = i * comps
                for k in range(comps):
                    out[base + k] = float(v[k])
        return out

    if n == len(counts):
        out = [0.0] * (corner_total * comps)
        k = 0
        for f in range(len(counts)):
            c = counts[f]
            if c < 3:
                continue
            v = values[f]
            if comps == 1:
                fv = float(v)
                for _ in range(c):
                    out[k] = fv
                    k += 1
            else:
                cc = [float(v[q]) for q in range(comps)]
                for _ in range(c):
                    base = k * comps
                    for q in range(comps):
                        out[base + q] = cc[q]
                    k += 1
        return out

    if n >= 1:
        v = values[0]
        if comps == 1:
            return [float(v)] * corner_total
        cc = [float(v[q]) for q in range(comps)]
        return cc * corner_total
    return [0.0] * (corner_total * comps)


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


def _build_mesh_np_fast(prim, tc, buffers: Buffers, mat_index: int, mesh,
                        pts, counts, idx):
    """numpy fast path for the common (non-flipped, non-degenerate) mesh.

    pxr Vt arrays convert to numpy with zero copy; gathering vertex-interpolated
    primvars to per-corner takes ~0.05 s instead of ~5 s per million vertices.
    Returns None when the mesh needs the general per-face path."""
    if np is None:
        return None
    pts_np = np.asarray(pts)
    counts_np = np.asarray(counts, dtype=np.int32)
    idx_np = np.asarray(idx, dtype=np.int32)
    if counts_np.size == 0 or idx_np.size == 0:
        return None
    if int(counts_np.min()) < 3:
        return None
    corner_total = int(counts_np.sum())
    if corner_total == 0 or int(idx_np.size) != corner_total:
        return None
    num_verts = int(pts_np.shape[0]) if pts_np.ndim >= 2 else int(pts_np.size // 3)
    if int(idx_np.min()) < 0 or int(idx_np.max()) >= num_verts:
        return None
    left_handed = False
    try:
        left_handed = (mesh.GetOrientationAttr().Get(tc)
                       == UsdGeom.Tokens.leftHanded)
    except Exception:
        pass

    # Left-handed assets (MooreLane is entirely left-handed) need every face's
    # corner order reversed. Build the per-corner permutation vectorized:
    # rev[i] = start(face(i)) + (count(face(i)) - 1 - offset_in_face(i)).
    rev = None
    if left_handed:
        starts = np.zeros(counts_np.size, dtype=np.int32)
        if counts_np.size > 1:
            starts[1:] = np.cumsum(counts_np, dtype=np.int64)[:-1].astype(np.int32)
        face_id = np.repeat(np.arange(counts_np.size, dtype=np.int32), counts_np)
        within = np.arange(corner_total, dtype=np.int32) - starts[face_id]
        rev = starts[face_id] + counts_np[face_id] - 1 - within

    uv_vals, _ = primvar_flat(prim, "st", tc, 2)
    col_vals, _ = primvar_flat(prim, "displayColor", tc, 3)

    md = {
        "material": int(mat_index),
        "skin": -1,
        "numVertices": num_verts,
        "numFaces": int(counts_np.size),
        "vertices": buffers.add_np_f32(pts_np.reshape(-1)),
        "faceIndices": buffers.add_np_i32(idx_np[rev] if rev is not None else idx_np),
        "faceCounts": buffers.add_np_i32(counts_np),
        "hasUVs": uv_vals is not None,
        "texCoordComponents": 2 if uv_vals is not None else 0,
        "hasVertexColors": col_vals is not None,
        "vertexColorsAreMaterial": False,
    }

    def expand(vals, comps):
        a = np.asarray(vals)
        if a.ndim == 1:
            a = a.reshape(-1, 1) if comps == 1 else a.reshape(-1, comps)
        a = a.astype(np.float32, copy=False)
        n = a.shape[0]
        if n == corner_total:
            out = a
        elif n == num_verts:
            out = a[idx_np]
        elif n == len(counts_np):
            out = np.repeat(a, counts_np, axis=0)
        elif n >= 1:
            out = np.tile(a[:1], (corner_total, 1))
        else:
            out = np.zeros((corner_total, comps), np.float32)
        if rev is not None:
            out = out[rev]
        return np.ascontiguousarray(out, dtype=np.float32).reshape(-1)

    if uv_vals is not None:
        md["uvs"] = buffers.add_np_f32(expand(uv_vals, 2))
    if col_vals is not None:
        md["vertexColors"] = buffers.add_np_f32(expand(col_vals, 3))
    return md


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

    if np is not None:
        fast = _build_mesh_np_fast(prim, tc, buffers, mat_index, mesh,
                                   pts, counts, idx)
        if fast is not None:
            return fast

    num_verts = len(pts)
    corner_total = sum(c for c in counts if c >= 3)
    if corner_total == 0 or len(idx) < corner_total:
        return None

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

    # Fast path: no winding flip, all faces >= triangles, and the per-corner
    # primvars already line up. USD's faceVertexIndices is already the
    # per-corner order, so no per-face copy is needed. This is the common case
    # for DCC exports and is the difference between minutes and seconds on
    # multi-million-vertex assemblies.
    fast = False
    try:
        indices_ok = (num_verts == 0) or (min(idx) >= 0 and max(idx) < num_verts)
        fast = (not left_handed and len(counts) > 0 and min(counts) >= 3 and
                corner_total == len(idx) and indices_ok and
                (corner_uv is None or len(corner_uv) == corner_total * 2) and
                (corner_col is None or len(corner_col) == corner_total * 3))
    except Exception:
        fast = False

    if fast:
        face_counts = counts
        face_indices = idx
        uvs = corner_uv
        cols = corner_col
    else:
        counts_l = [int(c) for c in counts]
        idx_l = [int(i) for i in idx]
        face_counts = []
        face_indices = []
        uvs = []
        cols = []
        src = 0
        for f in range(len(counts_l)):
            c = counts_l[f]
            if c < 3:
                src += max(c, 0)
                continue
            corners = idx_l[src:src + c]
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
        "vertices": buffers.add_vec3(pts),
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
    # Depending on the USD version, GetConnectedSource()[0] is a
    # UsdShade.Shader or a UsdShade.ConnectableAPI wrapper; normalize to the
    # Shader schema so GetIdAttr()/GetInput() work.
    try:
        if not isinstance(shader, UsdShade.Shader):
            prim = shader.GetPrim()
            if prim:
                shader = UsdShade.Shader(prim)
    except Exception:
        pass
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
            # GetInput() can return a valid input object whose value is None
            # (unauthored / connected). Only a real value may enable emission —
            # to_float3(None, [1,1,1]) would otherwise make every material
            # emissive white.
            ev = em.Get(tc)
            if ev is not None:
                m["emission"] = to_float3(ev, m["emission"])
                if any(c > 0.0 for c in m["emission"]):
                    m["emissionStrength"] = 1.0
        nrm = inp("normal")
        if nrm is not None:
            path, _ch = map_path_from_input(nrm, base_dir)
            # Some exporters wire AO/roughness/albedo images into inputs:normal
            # (classroom does this on most materials). Using those as tangent
            # normals causes dark shading artifacts; only accept files whose
            # name looks like a real normal map (same filter as ReadGeoArchiveUsd).
            if path:
                base = os.path.basename(path).lower()
                if any(tok in base for tok in ("normal", "_nrm", "norm_", "_norm", "bump")):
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
        self.cameras = []
        self.lights = []
        self.up_axis = "Y"
        self.meters_per_unit = 1.0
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
        # Xform animation: sample the composed local matrix at every authored
        # xformOp time code (tps-normalised seconds). Consumers linearly
        # interpolate between samples; integer-frame playback lands exactly on
        # a sample.
        anim = None
        try:
            x = UsdGeom.Xformable(prim)
            if x:
                tset = set()
                for op in x.GetOrderedXformOps():
                    try:
                        tset.update(op.GetAttr().GetTimeSamples())
                    except Exception:
                        pass
                if len(tset) >= 2:
                    times = sorted(tset)
                    mats = []
                    for t in times:
                        m = x.GetLocalTransformation(Usd.TimeCode(float(t)))
                        mats.extend(mat_colmajor(m))
                    tps = self.tps if self.tps > 1e-9 else 24.0
                    anim = {"times": [float(t) / tps for t in times],
                            "matrices": self.buffers.add_f32(mats)}
        except Exception:
            anim = None
        if anim is not None:
            node["anim"] = anim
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
            protos.append({
                "path": str(pprim.GetPath()),
                "name": pprim.GetName(),
                "meshes": self.collect_prototype_meshes(pprim),
            })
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
        for gi, proto in enumerate(protos):
            meshes = proto["meshes"]
            entry = {
                "path": proto["path"],
                "name": proto["name"],
                "instanceCount": len(groups[gi]) // 16,
                "meshIndices": [m[0] for m in meshes],
                "meshPaths": [m[1] for m in meshes],
                "meshNames": [m[2] for m in meshes],
            }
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
        """Bake the prototype subtree (relative to the instancer) into meshes.

        Returns a list of (meshIndex, primPath, primName) so the Archive
        Contents tree can list the prototype meshes and the material-override
        picker can address them by their real USD paths."""
        meshes = []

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
                    meshes.append((mi, str(prim.GetPath()), prim.GetName()))
            for c in prim.GetChildren():
                recurse(c, combined)

        recurse(proto_prim, identity())
        return meshes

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
            raw = self.buffers.raw(desc["offset"], desc["count"] * 4)
            verts = list(struct.unpack("<%df" % desc["count"], raw))
            out = [0.0] * len(verts)
            for v in range(0, len(verts), 3):
                x, y, z = verts[v], verts[v + 1], verts[v + 2]
                out[v] = bake_matrix[0] * x + bake_matrix[4] * y + bake_matrix[8] * z + bake_matrix[12]
                out[v + 1] = bake_matrix[1] * x + bake_matrix[5] * y + bake_matrix[9] * z + bake_matrix[13]
                out[v + 2] = bake_matrix[2] * x + bake_matrix[6] * y + bake_matrix[10] * z + bake_matrix[14]
            md["vertices"] = self.buffers.add_f32(out)
        # Mesh point animation: per-time vertex samples so the neutral archive
        # evaluates frames without pxr. Topology animation (faceVertexCounts /
        # faceVertexIndices) is not carried in v1; those meshes stay at rest.
        if bake_matrix is None:
            ts = []
            try:
                pts = UsdGeom.Mesh(prim).GetPointsAttr()
                ts = list(pts.GetTimeSamples())
            except Exception:
                ts = []
            if len(ts) >= 2:
                times = []
                flat = []
                nverts = int(md.get("numVertices", 0))
                ok = nverts > 0
                for t in ts:
                    try:
                        pv = pts.Get(Usd.TimeCode(float(t)))
                    except Exception:
                        ok = False
                        break
                    if pv is None or len(pv) != nverts:
                        ok = False
                        break
                    for p in pv:
                        flat.extend((float(p[0]), float(p[1]), float(p[2])))
                    times.append(float(t) / (self.tps if self.tps > 1e-9 else 24.0))
                if ok and times:
                    md["anim"] = {"times": times,
                                  "points": self.buffers.add_f32(flat)}
        self.meshes.append(md)
        return len(self.meshes) - 1

    # --- scene objects -----------------------------------------------------
    def world_colmajor(self, prim):
        m = None
        try:
            x = UsdGeom.Xformable(prim)
            if x:
                m = mat_colmajor(x.ComputeLocalToWorldTransform(self.tc))
        except Exception:
            m = None
        if m is None:
            m = identity()
        return mat_mul(root_matrix(self.up_axis, self.meters_per_unit), m)

    def _attr(self, prim, name):
        try:
            return attr_authored(prim.GetAttribute(name), self.tc)
        except Exception:
            return None

    def collect_camera(self, prim):
        c = {
            "path": str(prim.GetPath()),
            "name": prim.GetName(),
            "world": self.world_colmajor(prim),
            "focalLength": 50.0,
            "hAperture": 20.955,
            "vAperture": 15.2908,
            "nearClip": 0.1,
            "farClip": 1000000.0,
            "orthographic": False,
            "shiftX": 0.0,
            "shiftY": 0.0,
            "sensorFit": 1,
        }
        f = self._attr(prim, "focalLength")
        ha = self._attr(prim, "horizontalAperture")
        va = self._attr(prim, "verticalAperture")
        af = f is not None and float(f) > 1e-9
        ah = ha is not None and float(ha) > 1e-9
        av = va is not None and float(va) > 1e-9
        f = float(f) if af else 0.0
        ha = float(ha) if ah else 0.0
        va = float(va) if av else 0.0
        # Some exporters author lens values in SCENE units (focal < 1 mm).
        # Re-express on a standard 24.576 mm film back: the FOV ratio is
        # preserved and the numbers are realistic (matches ReadGeoArchiveUsd).
        if af and f < 1.0 and ah and ha > 1e-6:
            ratio_f = f / ha
            ratio_v = (va / ha) if av else 0.5625
            std_h = 24.576
            c["hAperture"] = std_h
            c["vAperture"] = std_h * ratio_v
            c["focalLength"] = std_h * ratio_f
        elif af and f < 1.0:
            c["focalLength"] = 50.0
            c["hAperture"] = 24.576
            c["vAperture"] = 24.576 * 0.5625
        else:
            if af:
                c["focalLength"] = f
            if ah:
                c["hAperture"] = ha
            if av:
                c["vAperture"] = va
        offx = self._attr(prim, "horizontalApertureOffset")
        offy = self._attr(prim, "verticalApertureOffset")
        if ah and ha > 1e-9 and offx is not None:
            c["shiftX"] = float(offx) / ha
        if av and va > 1e-9 and offy is not None:
            c["shiftY"] = float(offy) / va
        cr = self._attr(prim, "clippingRange")
        if cr is not None and len(cr) >= 2:
            mpu = self.meters_per_unit if self.meters_per_unit > 1e-9 else 1.0
            if float(cr[0]) > 0.0:
                c["nearClip"] = float(cr[0]) * mpu
            if float(cr[1]) > float(cr[0]):
                c["farClip"] = float(cr[1]) * mpu
        proj = self._attr(prim, "projection")
        if proj is not None:
            c["orthographic"] = (str(proj) == "orthographic")
        self.cameras.append(c)

    def collect_light(self, prim):
        try:
            t = prim.GetTypeName()
        except Exception:
            t = ""
        l = {
            "path": str(prim.GetPath()),
            "name": prim.GetName(),
            "type": t,
            "world": self.world_colmajor(prim),
            "kind": 0,  # GEO_ARCHIVE_LIGHT_POINT
            "color": [1.0, 1.0, 1.0],
            "intensity": 1.0,
            "exposure": 0.0,
            "radius": 0.5,
            "width": 1.0,
            "height": 1.0,
            "length": 1.0,
            "angle": 45.0,
        }
        col = self._attr(prim, "inputs:color")
        if col is not None:
            l["color"] = to_float3(col, l["color"])
        inten = self._attr(prim, "inputs:intensity")
        if inten is not None:
            l["intensity"] = float(inten)
        expo = self._attr(prim, "inputs:exposure")
        if expo is not None:
            l["exposure"] = float(expo)
        if t == "RectLight":
            l["kind"] = 3  # GEO_ARCHIVE_LIGHT_AREA
            w = self._attr(prim, "inputs:width")
            h = self._attr(prim, "inputs:height")
            if w is not None and float(w) > 1e-6:
                l["width"] = float(w)
            if h is not None and float(h) > 1e-6:
                l["height"] = float(h)
        elif t == "DistantLight":
            l["kind"] = 1  # GEO_ARCHIVE_LIGHT_DISTANT
            ang = self._attr(prim, "inputs:angle")
            if ang is not None and float(ang) > 0.0:
                l["angle"] = float(ang) * 2.0
            else:
                l["angle"] = 0.53 * 2.0
        elif t == "DomeLight":
            l["kind"] = 4  # GEO_ARCHIVE_LIGHT_DOME
            tex = self._attr(prim, "inputs:texture:file")
            if tex is not None:
                fp = tex.path if isinstance(tex, Sdf.AssetPath) else str(tex)
                res = resolve_asset(fp, self.base_dir)
                if res and os.path.isfile(res):
                    l["textureFile"] = res
        elif t == "DiskLight":
            r = self._attr(prim, "inputs:radius")
            if r is not None and float(r) > 1e-6:
                l["radius"] = float(r)
        elif t == "CylinderLight":
            r = self._attr(prim, "inputs:radius")
            if r is not None and float(r) > 1e-6:
                l["radius"] = float(r)
            ln = self._attr(prim, "inputs:length")
            if ln is not None and float(ln) > 1e-6:
                l["length"] = float(ln)
        else:
            r = self._attr(prim, "inputs:radius")
            if r is not None and float(r) > 1e-6:
                l["radius"] = float(r)
        self.lights.append(l)

    def collect_scene_objects(self, prim):
        try:
            t = prim.GetTypeName()
        except Exception:
            t = ""
        is_camera = (t == "Camera")
        is_light = bool(t) and t.endswith("Light")
        if is_camera or is_light:
            self.scene_objects.append({
                "path": str(prim.GetPath()),
                "name": prim.GetName(),
                "type": t,
            })
            if is_camera:
                self.collect_camera(prim)
            else:
                self.collect_light(prim)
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
    tps = 24.0
    try:
        if stage.GetTimeCodesPerSecond():
            tps = float(stage.GetTimeCodesPerSecond())
    except Exception:
        pass
    buffers = Buffers()
    em = Emitter(stage, tc, base_dir, buffers)
    em.up_axis = str(up)
    em.meters_per_unit = float(mpu)
    em.tps = tps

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

    # Animation range over the emitted node/mesh samples (tps-normalised
    # seconds). Prefer the stage's authored range when it spans more than one
    # time code; otherwise fall back to the sample extremes.
    anim_begin = 0.0
    anim_end = 0.0
    all_times = []
    for n in em.nodes:
        a = n.get("anim")
        if a:
            all_times.extend(a["times"])
    for m in em.meshes:
        a = m.get("anim")
        if a:
            all_times.extend(a["times"])
    if all_times:
        mn = min(all_times)
        mx = max(all_times)
        try:
            if stage.HasAuthoredTimeCodeRange():
                s = float(stage.GetStartTimeCode()) / tps
                e = float(stage.GetEndTimeCode()) / tps
                if e > s:
                    mn, mx = s, e
        except Exception:
            pass
        if mx > mn:
            anim_begin = mn
            anim_end = mx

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
        "animTimeBegin": anim_begin,
        "animTimeEnd": anim_end,
        "reverseWinding": False,
        "nodes": em.nodes,
        "meshes": em.meshes,
        "materials": em.materials,
        "instancers": em.instancers,
        "sceneObjects": em.scene_objects,
        "cameras": em.cameras,
        "lights": em.lights,
    }
    blob = json.dumps(manifest, separators=(",", ":")).encode("utf-8")
    with open(out, "wb") as fh:
        fh.write(MAGIC)
        fh.write(struct.pack("<Q", len(blob)))
        fh.write(blob)
        buffers.write_to(fh)

    return {
        "nodes": len(em.nodes),
        "meshes": len(em.meshes),
        "materials": len(em.materials),
        "instancers": len(em.instancers),
        "cameras": len(em.cameras),
        "lights": len(em.lights),
        "animatedNodes": sum(1 for n in em.nodes if n.get("anim")),
        "animatedMeshes": sum(1 for m in em.meshes if m.get("anim")),
        "animRange": [anim_begin, anim_end],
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
    ap.add_argument("--input", help="source .usd/.usda/.usdc/.usdz")
    ap.add_argument("--out", help="output .usdarc file")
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
    if not args.input or not args.out:
        ap.error("--input and --out are required")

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


