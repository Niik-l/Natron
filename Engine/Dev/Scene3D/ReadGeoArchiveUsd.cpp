/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

// USD (.usd / .usda / .usdc / .usdz) ARCHIVE import for ReadGeo, backed by the
// vendored tinyusdz reader (libs/tinyusdz, Apache-2.0).
//
// Phase 1 is READ-ONLY and STATIC: the file's prim hierarchy is walked once
// into GeoArchiveResult (node entries with the composed local xform matrix,
// one child mesh entry per GeomMesh), PBR factors come from the bound
// UsdPreviewSurface shader, and the Stage is released right after the walk.
// Because nothing references the Stage afterwards, evaluateUsdArchiveFrame
// just replays the rest pose every frame.
//
// Layout conversions:
//  - tinyusdz matrix4d is ROW-major (translation in row 3, m[3][0..2]); the
//    Natron column-major float[16] is its transpose.
//  - stage metersPerUnit + upAxis are folded into GeoArchiveResult::rootMatrix
//    so nodes and meshes stay in file space (the same convention FBX uses).
//
// Deliberately out of scope for phase 1: animation, skinning, morph targets,
// instancers, textures/UVTexture networks, GeomSubset multi-material splits,
// camera/lights, NURBS/curves, references/payloads (load do_composition off).

#include "ReadGeoImport.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef NATRON_HAVE_USD

#include "tinyusdz.hh"

NATRON_NAMESPACE_ENTER

namespace {

using tinyusdz::Animatable;
using tinyusdz::Axis;
using tinyusdz::GeomMesh;
using tinyusdz::GeomPrimvar;
using tinyusdz::Interpolation;
using tinyusdz::Material;
using tinyusdz::Orientation;
using tinyusdz::Path;
using tinyusdz::Prim;
using tinyusdz::Relationship;
using tinyusdz::Shader;
using tinyusdz::Stage;
using tinyusdz::TypedAttributeWithFallback;
using tinyusdz::UsdPreviewSurface;

// Convert tinyusdz's row-vector matrix4d (translation in the last ROW,
// m[3][0..2]) into Natron's column-vector, column-major float[16]
// (translation in out[12..14]). This needs a transpose, not a plain copy:
//   Natron[row][col] = tinyusdz[col][row]
void
usdMatToColumnMajor(const tinyusdz::value::matrix4d& src, float out[16])
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[c * 4 + r] = (float)src.m[c][r];
        }
    }
}

// Read an authored scalar fallback attribute at the static (rest) time.
template <typename T>
bool
usdStaticValue(const TypedAttributeWithFallback<Animatable<T> >& a, T* out)
{
    if (!a.authored() || a.is_blocked() || a.is_connection()) {
        return false;
    }
    return a.get_value().get(0.0, out);
}

// Build a 4x4 column-major root matrix converting the stage's authored units
// and up-axis into Natron's meters / Y-up world convention.
void
usdBuildRootMatrix(const Stage& stage, float out[16])
{
    geoArchiveMatIdentity(out);

    double scale = 1.0;
    if (stage.metas().metersPerUnit.authored()) {
        const double v = stage.metas().metersPerUnit.get_value();
        if (v > 1e-12) scale = v;
    }

    Axis up = Axis::Y;
    if (stage.metas().upAxis.authored()) {
        up = stage.metas().upAxis.get_value();
    }

    if (up == Axis::Z) {
        // Z-up -> Y-up: (x, y, z) => (x, z, -y).
        out[0]  = (float)scale; out[1]  = 0.f;          out[2]  = 0.f;  out[3]  = 0.f;
        out[4]  = 0.f;          out[5]  = 0.f;          out[6]  = (float)-scale; out[7] = 0.f;
        out[8]  = 0.f;          out[9]  = (float)scale; out[10] = 0.f;  out[11] = 0.f;
        out[12] = 0.f;          out[13] = 0.f;          out[14] = 0.f;  out[15] = 1.f;
    } else {
        out[0]  = (float)scale;
        out[5]  = (float)scale;
        out[10] = (float)scale;
        out[15] = 1.f;
    }
}

// Pull the target prim path out of a material binding relationship.
std::string
usdBindingTarget(const Relationship& rel)
{
    if (rel.type == Relationship::Type::Path) {
        return rel.targetPath.prim_part();
    }
    if (rel.type == Relationship::Type::PathVector && !rel.targetPathVector.empty()) {
        return rel.targetPathVector.front().prim_part();
    }
    return std::string();
}

// Resolve the UsdPreviewSurface behind a material binding, if any. `stage`
// must outlive the call. Returns the shader prim's UsdPreviewSurface pointer
// or NULL.
const UsdPreviewSurface*
usdResolvePreviewSurface(const Stage& stage, const GeomMesh& mesh)
{
    if (!mesh.materialBinding.has_value()) {
        return NULL;
    }
    const std::string matPath = usdBindingTarget(mesh.materialBinding.value());
    if (matPath.empty()) {
        return NULL;
    }

    const Prim* matPrim = NULL;
    if (!stage.find_prim_at_path(Path(matPath, ""), matPrim) || !matPrim) {
        return NULL;
    }
    const Material* mat = matPrim->as<Material>();
    if (!mat || !mat->surface.authored() || mat->surface.get_connections().empty()) {
        return NULL;
    }

    const std::string shaderPath = mat->surface.get_connections().front().prim_part();
    if (shaderPath.empty()) {
        return NULL;
    }
    const Prim* shaderPrim = NULL;
    if (!stage.find_prim_at_path(Path(shaderPath, ""), shaderPrim) || !shaderPrim) {
        return NULL;
    }
    const Shader* shader = shaderPrim->as<Shader>();
    if (!shader) {
        return NULL;
    }
    return shader->value.as<UsdPreviewSurface>();
}

// Fill a GeoImportMaterial from a UsdPreviewSurface's scalar/color factors.
// Texture/UVTexture networks are not followed in phase 1.
void
usdFillMaterial(GeoImportMaterial& mat, const UsdPreviewSurface& ps)
{
    mat.present = true;

    tinyusdz::value::color3f col;
    if (usdStaticValue(ps.diffuseColor, &col)) {
        mat.baseColor[0] = col.r;
        mat.baseColor[1] = col.g;
        mat.baseColor[2] = col.b;
    }
    if (usdStaticValue(ps.emissiveColor, &col)) {
        mat.emission[0] = col.r;
        mat.emission[1] = col.g;
        mat.emission[2] = col.b;
        mat.emissionStrength =
            (col.r == 0.0f && col.g == 0.0f && col.b == 0.0f) ? 0.0 : 1.0;
    }

    float f = 0.f;
    if (usdStaticValue(ps.roughness, &f)) mat.roughness = f;
    if (usdStaticValue(ps.metallic, &f)) mat.metallic = f;
    if (usdStaticValue(ps.opacity, &f)) mat.opacity = f;
    if (usdStaticValue(ps.ior, &f)) mat.ior = f;

    int workflow = 0;
    if (usdStaticValue(ps.useSpecularWorkflow, &workflow) && workflow) {
        tinyusdz::value::color3f spec;
        if (usdStaticValue(ps.specularColor, &spec)) {
            mat.specular = (spec.r + spec.g + spec.b) / 3.0;
        }
    }
}

// Index of the material for a mesh prim, de-duplicating by material prim path.
int
usdMaterialIndex(const Stage& stage, const GeomMesh& mesh,
                 std::vector<GeoImportMaterial>* materials,
                 std::map<std::string, int>* byPath)
{
    if (!mesh.materialBinding.has_value()) {
        return -1;
    }
    const std::string matPath = usdBindingTarget(mesh.materialBinding.value());
    if (matPath.empty()) {
        return -1;
    }
    std::map<std::string, int>::const_iterator it = byPath->find(matPath);
    if (it != byPath->end()) {
        return it->second;
    }

    const UsdPreviewSurface* ps = usdResolvePreviewSurface(stage, mesh);
    if (!ps) {
        return -1;
    }

    GeoImportMaterial mat;
    usdFillMaterial(mat, *ps);
    // Name the shader after the material prim so Cryptomatte's per-material
    // layer matches the file.
    const Prim* matPrim = NULL;
    if (stage.find_prim_at_path(Path(matPath, ""), matPrim) && matPrim) {
        mat.name = matPrim->element_name();
    }

    const int idx = (int)materials->size();
    materials->push_back(mat);
    (*byPath)[matPath] = idx;
    return idx;
}

// Build a MeshData from a GeomMesh: n-gon faces, per-corner UVs, optional
// left-handed winding flip. Returns false when the mesh has no usable points
// or faces.
bool
usdBuildMesh(const GeomMesh& gm, MeshData* mesh)
{
    const std::vector<tinyusdz::value::point3f> pts = gm.get_points();
    const std::vector<int32_t> counts = gm.get_faceVertexCounts();
    const std::vector<int32_t> indices = gm.get_faceVertexIndices();
    if (pts.empty() || counts.empty() || indices.empty()) {
        return false;
    }

    const std::size_t numVerts = pts.size();
    mesh->vertices.resize(numVerts * 3);
    for (std::size_t i = 0; i < numVerts; ++i) {
        mesh->vertices[i * 3]     = pts[i].x;
        mesh->vertices[i * 3 + 1] = pts[i].y;
        mesh->vertices[i * 3 + 2] = pts[i].z;
    }
    mesh->numVertices = numVerts;

    std::size_t cornerTotal = 0;
    for (std::size_t f = 0; f < counts.size(); ++f) {
        if (counts[f] >= 3) cornerTotal += (std::size_t)counts[f];
    }
    if (cornerTotal == 0 || indices.size() < cornerTotal) {
        return false;
    }

    // UVs: resolve the "st" primvar to a per-corner array (2 floats/corner).
    std::vector<float> cornerUV;
    GeomPrimvar stPv;
    std::string pvErr;
    if (gm.get_primvar("st", &stPv, &pvErr) && stPv.has_value()) {
        std::vector<tinyusdz::value::texcoord2f> flat;
        bool ok = stPv.flatten_with_indices(&flat);
        if (!ok) {
            std::vector<tinyusdz::value::float2> flat2;
            ok = stPv.flatten_with_indices(&flat2);
            if (ok) {
                flat.reserve(flat2.size());
                for (std::size_t i = 0; i < flat2.size(); ++i) {
                    tinyusdz::value::texcoord2f t;
                    t.s = flat2[i][0];
                    t.t = flat2[i][1];
                    flat.push_back(t);
                }
            }
        }
        if (ok && !flat.empty()) {
            const Interpolation interp = stPv.get_interpolation();
            const std::size_t faceCount = counts.size();
            if ((interp == Interpolation::FaceVarying || interp == Interpolation::Varying) &&
                flat.size() == cornerTotal) {
                cornerUV.resize(cornerTotal * 2);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerUV[i * 2]     = flat[i].s;
                    cornerUV[i * 2 + 1] = flat[i].t;
                }
            } else if ((interp == Interpolation::Vertex || interp == Interpolation::Varying) &&
                       flat.size() == numVerts) {
                cornerUV.resize(cornerTotal * 2);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    const int32_t vi = indices[i];
                    if (vi >= 0 && (std::size_t)vi < flat.size()) {
                        cornerUV[i * 2]     = flat[(std::size_t)vi].s;
                        cornerUV[i * 2 + 1] = flat[(std::size_t)vi].t;
                    }
                }
            } else if ((interp == Interpolation::Uniform) && flat.size() == faceCount) {
                cornerUV.resize(cornerTotal * 2);
                std::size_t k = 0;
                for (std::size_t f = 0; f < faceCount; ++f) {
                    const int32_t c = counts[f];
                    if (c < 3) continue;
                    for (int32_t i = 0; i < c; ++i) {
                        cornerUV[k * 2]     = flat[f].s;
                        cornerUV[k * 2 + 1] = flat[f].t;
                        ++k;
                    }
                }
            } else if (flat.size() == cornerTotal) {
                cornerUV.resize(cornerTotal * 2);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerUV[i * 2]     = flat[i].s;
                    cornerUV[i * 2 + 1] = flat[i].t;
                }
            } else if (flat.size() == numVerts) {
                cornerUV.resize(cornerTotal * 2);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    const int32_t vi = indices[i];
                    if (vi >= 0 && (std::size_t)vi < flat.size()) {
                        cornerUV[i * 2]     = flat[(std::size_t)vi].s;
                        cornerUV[i * 2 + 1] = flat[(std::size_t)vi].t;
                    }
                }
            } else {
                // Constant / unresolvable: replicate the first value.
                cornerUV.assign(cornerTotal * 2, 0.0f);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerUV[i * 2]     = flat.front().s;
                    cornerUV[i * 2 + 1] = flat.front().t;
                }
            }
        }
    }

    mesh->faceCounts.clear();
    mesh->faceIndices.clear();
    if (!cornerUV.empty()) mesh->uvs.clear();

    std::size_t src = 0;
    for (std::size_t f = 0; f < counts.size(); ++f) {
        const int32_t c = counts[f];
        if (c < 3) {
            src += (c > 0) ? (std::size_t)c : 0;
            continue;
        }
        bool valid = true;
        for (int32_t i = 0; i < c; ++i) {
            const int32_t vi = indices[src + (std::size_t)i];
            if (vi < 0 || (std::size_t)vi >= numVerts) { valid = false; break; }
        }
        if (!valid) {
            src += (std::size_t)c;
            continue;
        }
        mesh->faceCounts.push_back(c);
        for (int32_t i = 0; i < c; ++i) {
            mesh->faceIndices.push_back((int)indices[src + (std::size_t)i]);
            if (!cornerUV.empty()) {
                const std::size_t ci = src + (std::size_t)i;
                mesh->uvs.push_back(cornerUV[ci * 2]);
                mesh->uvs.push_back(cornerUV[ci * 2 + 1]);
            }
        }
        src += (std::size_t)c;
    }

    if (mesh->faceCounts.empty()) {
        return false;
    }

    mesh->numFaces = mesh->faceCounts.size();
    mesh->hasUVs = !mesh->uvs.empty();
    mesh->texCoordComponents = mesh->hasUVs ? 2 : 0;
    geoArchiveMatIdentity(mesh->transform);

    if (gm.orientation.get_value() == Orientation::LeftHanded) {
        reverseMeshWinding(*mesh);
    }
    return true;
}

// True when this prim or any descendant is a GeomMesh. Used to prune
// Material/Shader/camera/light subtrees, which are not part of the imported
// geometry hierarchy in phase 1.
bool
usdSubtreeHasMesh(const Prim& prim)
{
    if (prim.as<GeomMesh>()) {
        return true;
    }
    const std::vector<Prim>& kids = prim.children();
    for (std::size_t c = 0; c < kids.size(); ++c) {
        if (usdSubtreeHasMesh(kids[c])) {
            return true;
        }
    }
    return false;
}

// Depth-first walk of the stage's root prims: one transform node entry per
// prim, plus a mesh child entry per GeomMesh (same shape as the glTF/FBX
// archives). Parents always precede children.
struct UsdWalk
{
    const Stage* stage;
    std::vector<GeoArchiveNodeData>* nodes;
    std::vector<GeoArchiveMeshData>* meshes;
    std::vector<GeoImportMaterial>* materials;
    std::map<std::string, int>* materialByPath;
    int* skippedPrims;

    void run(const Prim& prim, int parentEntryIdx, const std::string& parentPath)
    {
        const GeomMesh* gm = prim.as<GeomMesh>();
        if (!gm) {
            const std::vector<Prim>& kids = prim.children();
            bool hasMeshBelow = false;
            for (std::size_t c = 0; c < kids.size(); ++c) {
                if (usdSubtreeHasMesh(kids[c])) {
                    hasMeshBelow = true;
                    break;
                }
            }
            if (!hasMeshBelow) {
                // No geometry below: prune material/shader/light/camera prims.
                if (prim.prim_type_name() == "Mesh") {
                    ++(*skippedPrims); // typed Mesh but unusable points/faces
                }
                return;
            }
        }

        std::string name = prim.element_name();
        if (name.empty()) name = "prim";
        const std::string fullPath = parentPath.empty()
                                         ? ("/" + name)
                                         : (parentPath + "/" + name);

        GeoArchiveNodeData nd;
        nd.fullPath = fullPath;
        nd.name = name;
        nd.parentIndex = parentEntryIdx;
        nd.isMesh = false;
        nd.hasTrs = false;

        bool resetStack = false;
        const tinyusdz::value::matrix4d local =
            tinyusdz::GetLocalTransform(prim, &resetStack);
        usdMatToColumnMajor(local, nd.localMatrix);
        if (resetStack) {
            // !resetXformStack! is rare; phase 1 treats it as a normal local
            // (the parent chain still composes). Note it for diagnostics.
            if (std::getenv("NATRON_DEBUG_GEOIO")) {
                std::fprintf(stderr, "[GEOIO-USD] prim '%s' has resetXformStack\n",
                             fullPath.c_str());
            }
        }

        const int thisIdx = (int)nodes->size();
        nodes->push_back(nd);

        if (gm) {
            MeshDataPtr meshPtr(new MeshData());
            if (usdBuildMesh(*gm, meshPtr.get())) {
                GeoArchiveMeshData md;
                md.mesh = meshPtr;
                md.materialIndex = -1;
                if (stage) {
                    md.materialIndex = usdMaterialIndex(*stage, *gm, materials,
                                                       materialByPath);
                }
                const int meshIdx = (int)meshes->size();
                meshes->push_back(md);

                GeoArchiveNodeData me;
                me.fullPath = fullPath;
                me.name = name;
                me.parentIndex = thisIdx;
                me.isMesh = true;
                me.meshIndex = meshIdx;
                geoArchiveMatIdentity(me.localMatrix);
                nodes->push_back(me);
            } else {
                ++(*skippedPrims);
            }
        } else if (prim.prim_type_name() == "Mesh") {
            // Typed as Mesh but points/faces unusable (e.g. subdivision cage).
            ++(*skippedPrims);
        }

        const std::vector<Prim>& children = prim.children();
        for (std::size_t c = 0; c < children.size(); ++c) {
            run(children[c], thisIdx, fullPath);
        }
    }
};

} // anonymous namespace

// --- parsing ---------------------------------------------------------------

GeoArchiveResult
loadUsdArchiveImport(const std::string& path)
{
    GeoArchiveResult result;

    tinyusdz::USDLoadOptions options;
    options.load_assets = false;      // no textures in phase 1
    options.do_composition = false;   // do not pull references/payloads
    options.max_memory_limit_in_mb = 16384;

    Stage stage;
    std::string warn;
    std::string err;
    if (!tinyusdz::LoadUSDFromFile(path, &stage, &warn, &err, options)) {
        result.error = "tinyusdz failed to parse the USD file";
        if (!err.empty()) {
            result.error += ": " + err;
        } else if (!warn.empty()) {
            result.error += ": " + warn;
        }
        return result;
    }

    if (stage.root_prims().empty()) {
        result.error = "The USD file has no root prims";
        return result;
    }

    {
        float root[16];
        usdBuildRootMatrix(stage, root);
        result.rootMatrix.assign(root, root + 16);
    }

    std::map<std::string, int> materialByPath;
    int skipped = 0;

    UsdWalk walk;
    walk.stage = &stage;
    walk.nodes = &result.nodes;
    walk.meshes = &result.meshes;
    walk.materials = &result.materials;
    walk.materialByPath = &materialByPath;
    walk.skippedPrims = &skipped;

    const std::vector<Prim>& roots = stage.root_prims();
    for (std::size_t i = 0; i < roots.size(); ++i) {
        walk.run(roots[i], -1, "");
    }

    if (result.meshes.empty() && skipped == 0) {
        result.error = "The USD file contains no GeomMesh prims";
        return result;
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO-USD] parse '%s': nodes=%d meshes=%d materials=%d "
                     "skippedMeshes=%d rootMatrix=present\n",
                     path.c_str(), (int)result.nodes.size(),
                     (int)result.meshes.size(), (int)result.materials.size(), skipped);
    }

    result.ok = true;
    return result;
}

// --- frame evaluation ------------------------------------------------------

void
evaluateUsdArchiveFrame(const GeoArchiveResult& data,
                        double /*srcTime*/,
                        GeoArchiveFrameEval& out,
                        const GeoArchiveMorphOverride* /*morphOverride*/)
{
    const std::size_t nNodes = data.nodes.size();
    out.nodeLocals.resize(nNodes * 16);
    for (std::size_t i = 0; i < nNodes; ++i) {
        std::memcpy(&out.nodeLocals[i * 16], data.nodes[i].localMatrix,
                    16 * sizeof(float));
    }

    out.deformed.resize(data.meshes.size());
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        out.deformed[m] = data.meshes[m].mesh;
    }
}

NATRON_NAMESPACE_EXIT

#else // !NATRON_HAVE_USD

NATRON_NAMESPACE_ENTER

GeoArchiveResult
loadUsdArchiveImport(const std::string& /*path*/)
{
    GeoArchiveResult result;
    result.error =
        "USD support was not built into this Natron binary (NATRON_HAVE_USD is off).";
    return result;
}

void
evaluateUsdArchiveFrame(const GeoArchiveResult& data,
                        double /*srcTime*/,
                        GeoArchiveFrameEval& out,
                        const GeoArchiveMorphOverride* /*morphOverride*/)
{
    out.nodeLocals.resize(data.nodes.size() * 16);
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        geoArchiveMatIdentity(&out.nodeLocals[i * 16]);
    }
    out.deformed.resize(data.meshes.size());
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        out.deformed[m] = data.meshes[m].mesh;
    }
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_USD
