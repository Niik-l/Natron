/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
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
// READ-ONLY. The file's prim hierarchy is walked once into GeoArchiveResult
// (node entries with the rest local xform matrix, one child mesh entry per
// GeomMesh, PBR factors from the bound UsdPreviewSurface shader). The Stage
// stays alive with the archive node so evaluateUsdArchiveFrame can re-sample
// time-sampled xformOps and mesh `points` per rendered frame.
//
// Layout conversions:
//  - tinyusdz matrix4d is ROW-major (translation in row 3, m[3][0..2]); the
//    Natron column-major float[16] is its transpose.
//  - stage metersPerUnit + upAxis are folded into GeoArchiveResult::rootMatrix
//    so nodes and meshes stay in file space (the same convention FBX uses).
//  - USD time codes are converted to Natron seconds: the stage's
//    timeCodesPerSecond maps one time-code to 1/tps seconds, and the effective
//    first time code (authored startTimeCode, else the first key) is aligned
//    with Natron's first frame. GeoArchiveResult::animTimeBegin holds that
//    offset in seconds; the evaluator rebuilds the time code from it.
//
// Still out of scope: skinning (UsdSkel), morph targets / blend shapes,
// instancers, textures/UVTexture networks, GeomSubset multi-material splits,
// camera/lights, NURBS/curves, references/payloads (load do_composition off).
// Per-frame UV primvars are read when a mesh is rebuilt for topology change;
// points-only deformation takes the fast path (copies the rest mesh).

#include "ReadGeoImport.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#ifdef NATRON_HAVE_USD

#include "tinyusdz.hh"
#include "xform.hh"

NATRON_NAMESPACE_ENTER

namespace {

using tinyusdz::Animatable;
using tinyusdz::Attribute;
using tinyusdz::Axis;
using tinyusdz::GeomMesh;
using tinyusdz::GeomPrimvar;
using tinyusdz::Interpolation;
using tinyusdz::Material;
using tinyusdz::Orientation;
using tinyusdz::Path;
using tinyusdz::Prim;
using tinyusdz::Property;
using tinyusdz::Relationship;
using tinyusdz::Shader;
using tinyusdz::Stage;
using tinyusdz::TypedAttribute;
using tinyusdz::TypedAttributeWithFallback;
using tinyusdz::UsdPreviewSurface;
using tinyusdz::UsdUVTexture;
using tinyusdz::UsdPrimvarReader_float3;
using tinyusdz::Xformable;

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

// Resolve an asset reference (e.g. "textures/wall.jpg") against the USD file's
// directory. Absolute paths are used as-is. Returns the path only when the file
// exists on disk (an unusable path would otherwise become a broken knob value).
std::string
usdResolveAssetPath(const std::string& baseDir, const std::string& ref)
{
    if (ref.empty()) return std::string();
    std::string p = ref;
    // Strip surrounding @ signs (Sdf asset literal) if the parser kept them.
    if (p.size() >= 2 && p.front() == '@' && p.back() == '@') {
        p = p.substr(1, p.size() - 2);
    }
    const bool absolute = (!p.empty() && (p[0] == '/' || p[0] == '\\')) ||
                          (p.size() >= 2 && p[1] == ':');
    std::string full = absolute ? p
                                : (baseDir.empty() ? p : (baseDir + "/" + p));
    std::ifstream in(full.c_str(), std::ios::binary);
    if (in.good()) {
        return full;
    }
    return std::string();
}

// Read a plain asset-path property straight from a Shader struct's generic
// property map (fallback when the typed field is not wired by this tinyusdz
// build, e.g. flattened HumanFemale or a non-UsdUVTexture shader chain).
bool
usdPrimAssetPath(const Shader* sh, const char* name, std::string* out)
{
    if (!sh) return false;
    std::map<std::string, Property>::const_iterator it = sh->props.find(name);
    if (it == sh->props.end()) return false;
    const Attribute& a = it->second.get_attribute();
    nonstd::optional<tinyusdz::value::AssetPath> av =
        a.get_value<tinyusdz::value::AssetPath>();
    if (!av) return false;
    *out = av->GetAssetPath();
    return !out->empty();
}

// Connections for a shader input, read from the UsdPreviewSurface struct's
// generic property map (used when the typed field's connection list is empty).
std::vector<Path>
usdGenericConnections(const UsdPreviewSurface* ps, const char* input)
{
    std::vector<Path> out;
    if (!ps) return out;
    std::map<std::string, Property>::const_iterator it =
        ps->props.find(input);
    if (it == ps->props.end()) return out;
    const Attribute& a = it->second.get_attribute();
    out = a.connections();
    return out;
}

// Follow a shader input's connection(s) to a UsdUVTexture and return its
// resolved `file` path (empty when the input is a constant, not connected, or
// the source is not a UV texture).
std::string
usdConnectedTextureFile(const Stage& stage, const std::vector<Path>& conns,
                        const std::string& baseDir)
{
    if (conns.empty()) return std::string();
    const std::string shaderPath = conns.front().prim_part();
    if (shaderPath.empty()) return std::string();
    const Prim* p = NULL;
    if (!stage.find_prim_at_path(Path(shaderPath, ""), p) || !p) {
        return std::string();
    }
    // The connected prim is typed "Shader". Prefer the concrete UsdUVTexture
    // struct's `file`; fall back to the generic property map when the typed
    // struct is not populated for this file.
    const Shader* sh = p->as<Shader>();
    const UsdUVTexture* tex = sh ? sh->value.as<UsdUVTexture>() : NULL;
    std::string raw;
    bool fileAuthored = false;
    if (tex && tex->file.authored() && !tex->file.is_blocked()) {
        fileAuthored = true;
        const nonstd::optional<Animatable<tinyusdz::value::AssetPath> > pv =
            tex->file.get_value();
        if (pv) {
            tinyusdz::value::AssetPath ap;
            if (pv.value().get(0.0, &ap)) raw = ap.GetAssetPath();
        }
    }
    if (raw.empty()) {
        usdPrimAssetPath(sh, "inputs:file", &raw);
    }
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        int hasFile = (sh && sh->props.find("inputs:file") != sh->props.end()) ? 1 : 0;
        std::fprintf(stderr,
                     "[GEOIO-TEX] path='%s' tex=%d fileAuth=%d id='%s' nprops=%zu hasFile=%d raw='%s'\n",
                     shaderPath.c_str(), tex ? 1 : 0, fileAuthored ? 1 : 0,
                     sh ? sh->info_id.c_str() : "", sh ? sh->props.size() : 0,
                     hasFile, raw.c_str());
    }
    if (raw.empty()) return std::string();
    return usdResolveAssetPath(baseDir, raw);
}

// Output channel of a UsdUVTexture reference, e.g. `.outputs:r` -> 0,
// `.outputs:g` -> 1, `.outputs:b` -> 2. -1 when not an explicit channel.
int
usdConnectedTextureChannel(const std::vector<Path>& conns)
{
    if (conns.empty()) return -1;
    std::string prop = conns.front().prop_part();
    if (prop.empty()) return -1;
    if (prop.front() == '.') prop.erase(0, 1);
    std::string low = prop;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    const std::string prefix = "outputs:";
    if (low.size() <= prefix.size() ||
        low.compare(0, prefix.size(), prefix) != 0) {
        return -1;
    }
    const std::string name = low.substr(prefix.size());
    if (name == "r" || name == "red") return 0;
    if (name == "g" || name == "green") return 1;
    if (name == "b" || name == "blue") return 2;
    return -1;
}

// Follow a shader input's connection(s) to a UsdPrimvarReader_float3 and
// return its `inputs:varname` (e.g. "displayColor"). Empty/false when the
// input is a constant or connects to a texture/other shader.
bool
usdConnectedPrimvarName(const Stage& stage, const std::vector<Path>& conns,
                        std::string* out)
{
    out->clear();
    if (conns.empty()) return false;
    const std::string shaderPath = conns.front().prim_part();
    if (shaderPath.empty()) return false;
    const Prim* p = NULL;
    if (!stage.find_prim_at_path(Path(shaderPath, ""), p) || !p) {
        return false;
    }
    const Shader* sh = p->as<Shader>();
    if (!sh) return false;
    const UsdPrimvarReader_float3* pr = sh->value.as<UsdPrimvarReader_float3>();
    if (pr && pr->varname.authored() && !pr->varname.is_blocked()) {
        const nonstd::optional<Animatable<std::string> > pv = pr->varname.get_value();
        if (pv) {
            pv.value().get(0.0, out);
        }
    }
    if (out->empty()) {
        std::map<std::string, Property>::const_iterator it = sh->props.find("inputs:varname");
        if (it != sh->props.end()) {
            const Attribute& a = it->second.get_attribute();
            if (auto sv = a.get_value<std::string>()) {
                *out = *sv;
            }
        }
    }
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr, "[GEOIO-PRV] path='%s' id='%s' varname='%s'\n",
                     shaderPath.c_str(), sh->info_id.c_str(), out->c_str());
    }
    return !out->empty();
}

// Read a plain (non-fallback) asset attribute, e.g. DomeLight::file.
bool
usdAssetPathValue(const TypedAttribute<Animatable<tinyusdz::value::AssetPath> >& a,
                  std::string* out)
{
    if (!a.authored() || a.is_blocked()) return false;
    const nonstd::optional<Animatable<tinyusdz::value::AssetPath> > pv = a.get_value();
    if (!pv) return false;
    tinyusdz::value::AssetPath ap;
    if (!pv.value().get(0.0, &ap)) return false;
    *out = ap.GetAssetPath();
    return true;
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
usdResolvePreviewSurface(const Stage& stage, const GeomMesh& mesh,
                         const Prim** outShaderPrim = NULL)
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
    if (outShaderPrim) {
        *outShaderPrim = shaderPrim;
    }
    return shader->value.as<UsdPreviewSurface>();
}

// Fill a GeoImportMaterial from a UsdPreviewSurface: scalar/color factors plus
// the texture maps reached by following each input's connection to a
// UsdUVTexture (resolved against the USD file's directory).
void
usdFillMaterial(GeoImportMaterial& mat, const UsdPreviewSurface& ps,
                const Stage& stage, const std::string& baseDir)
{
    mat.present = true;

    tinyusdz::value::color3f col;
    const bool diffuseAuthored = usdStaticValue(ps.diffuseColor, &col);
    if (diffuseAuthored) {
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

    // --- Texture networks (UsdPreviewSurface inputs connected to UsdUVTexture)
    // Follow each input's connection to a UsdUVTexture and resolve its file.
    // The typed connection list is empty for some graphs (e.g. HumanFemale), so
    // fall back to the shader prim's generic property map.
    std::vector<Path> diffuseConns = ps.diffuseColor.get_connections();
    if (diffuseConns.empty()) {
        diffuseConns = usdGenericConnections(&ps, "inputs:diffuseColor");
    }
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr, "[GEOIO-MAT] typed=%zu gen=%zu\n",
                     ps.diffuseColor.get_connections().size(), diffuseConns.size());
    }
    const std::string diffuseTex =
        usdConnectedTextureFile(stage, diffuseConns, baseDir);
    if (!diffuseTex.empty()) {
        mat.diffuseMapPath = diffuseTex;
        // No scalar tint authored alongside the connection: use white so the
        // texture is not multiplied down by the 0.8 default base color.
        if (!diffuseAuthored) {
            mat.baseColor[0] = mat.baseColor[1] = mat.baseColor[2] = 1.0;
        }
    } else {
        // No texture: check for a primvar-driven color (UsdPrimvarReader_float3
        // with varname). HumanFemale's hair/iris/pupil materials use
        // displayColor; Blender imports that as a per-mesh color attribute.
        std::string varname;
        if (usdConnectedPrimvarName(stage, diffuseConns, &varname) &&
            varname == "displayColor") {
            mat.baseColorFromVertexColor = true;
            mat.baseColor[0] = mat.baseColor[1] = mat.baseColor[2] = 1.0;
        }
    }

    // Normal maps: only accept textures whose FILENAME looks like a normal map.
    // Some assets wire AO/roughness images into `inputs:normal`, and feeding
    // those as tangent-space normals produces sharp black shading artifacts.
    // Real normal maps (name contains normal/nrm/bump) are imported normally.
    {
        std::vector<Path> normalConns = ps.normal.get_connections();
        if (normalConns.empty()) {
            normalConns = usdGenericConnections(&ps, "inputs:normal");
        }
        const std::string normalTex =
            usdConnectedTextureFile(stage, normalConns, baseDir);
        if (!normalTex.empty() && normalTex != diffuseTex) {
            std::string low = normalTex;
            std::transform(low.begin(), low.end(), low.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
            if (low.find("normal") != std::string::npos ||
                low.find("_nrm") != std::string::npos ||
                low.find("_norm") != std::string::npos ||
                low.find("norm_") != std::string::npos ||
                low.find("bump") != std::string::npos) {
                mat.normalMapPath = normalTex;
            }
        }
    }

    std::vector<Path> roughConns = ps.roughness.get_connections();
    if (roughConns.empty()) {
        roughConns = usdGenericConnections(&ps, "inputs:roughness");
    }
    std::vector<Path> metalConns = ps.metallic.get_connections();
    if (metalConns.empty()) {
        metalConns = usdGenericConnections(&ps, "inputs:metallic");
    }
    const std::string roughTex =
        usdConnectedTextureFile(stage, roughConns, baseDir);
    const std::string metalTex =
        usdConnectedTextureFile(stage, metalConns, baseDir);
    // Honour the explicit UsdUVTexture output channel (outputs:r/g/b) instead
    // of assuming glTF's G=roughness/B=metallic packing.
    const int roughChan = usdConnectedTextureChannel(roughConns);
    const int metalChan = usdConnectedTextureChannel(metalConns);
    if (roughChan >= 0) mat.roughnessMapChannel = roughChan;
    if (metalChan >= 0) mat.metallicMapChannel = metalChan;
    if (!roughTex.empty() && roughTex == metalTex) {
        // Packed metallic-roughness texture: G=roughness, B=metallic.
        mat.metallicRoughnessMapPath = roughTex;
        mat.ormMetallicEnabled = true;
    } else if (!roughTex.empty()) {
        // Grayscale roughness map (G channel is the value); metallic stays the
        // scalar factor.
        mat.metallicRoughnessMapPath = roughTex;
        mat.ormMetallicEnabled = false;
    } else if (!metalTex.empty()) {
        mat.metallicRoughnessMapPath = metalTex;
        mat.ormMetallicEnabled = true;
    }

    std::vector<Path> opacityConns = ps.opacity.get_connections();
    if (opacityConns.empty()) {
        opacityConns = usdGenericConnections(&ps, "inputs:opacity");
    }
    const std::string opacityTex =
        usdConnectedTextureFile(stage, opacityConns, baseDir);
    if (!opacityTex.empty()) {
        if (opacityTex == diffuseTex) {
            // Opacity carried by the base-color texture's own alpha channel.
            mat.textureUsesAlpha = true;
        } else {
            mat.opacityMapPath = opacityTex;
        }
    }
}

// Index of the material for a mesh prim, de-duplicating by material prim path.
int
usdMaterialIndex(const Stage& stage, const GeomMesh& mesh,
                 std::vector<GeoImportMaterial>* materials,
                 std::map<std::string, int>* byPath,
                 const std::string& baseDir)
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
    usdFillMaterial(mat, *ps, stage, baseDir);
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

// Build a MeshData from a GeomMesh at time `t`: n-gon faces, per-corner UVs,
// optional left-handed winding flip. Returns false when the mesh has no usable
// points or faces.
bool
usdBuildMesh(const GeomMesh& gm, MeshData* mesh, double t)
{
    const std::vector<tinyusdz::value::point3f> pts =
        gm.get_points(t, tinyusdz::value::TimeSampleInterpolationType::Linear);
    const std::vector<int32_t> counts = gm.get_faceVertexCounts(t);
    const std::vector<int32_t> indices = gm.get_faceVertexIndices(t);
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
        bool ok = stPv.flatten_with_indices(
            t, &flat, tinyusdz::value::TimeSampleInterpolationType::Linear);
        if (!ok) {
            std::vector<tinyusdz::value::float2> flat2;
            ok = stPv.flatten_with_indices(
                t, &flat2, tinyusdz::value::TimeSampleInterpolationType::Linear);
            if (ok) {
                flat.reserve(flat2.size());
                for (std::size_t i = 0; i < flat2.size(); ++i) {
                    tinyusdz::value::texcoord2f tc;
                    tc.s = flat2[i][0];
                    tc.t = flat2[i][1];
                    flat.push_back(tc);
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

    // Per-corner vertex colors from primvars:displayColor. A UsdPreviewSurface
    // diffuseColor driven by UsdPrimvarReader_float3("displayColor") reads this
    // (HumanFemale hair/iris/pupil); Blender imports it as a color attribute.
    std::vector<float> cornerColor;
    {
        const std::vector<tinyusdz::value::color3f> flat = gm.get_displayColors(t);
        if (!flat.empty()) {
            const Interpolation interp = gm.get_displayColorsInterpolation();
            const std::size_t faceCount = counts.size();
            if ((interp == Interpolation::FaceVarying || interp == Interpolation::Varying) &&
                flat.size() == cornerTotal) {
                cornerColor.resize(cornerTotal * 3);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerColor[i * 3]     = flat[i].r;
                    cornerColor[i * 3 + 1] = flat[i].g;
                    cornerColor[i * 3 + 2] = flat[i].b;
                }
            } else if ((interp == Interpolation::Vertex || interp == Interpolation::Varying) &&
                       flat.size() == numVerts) {
                cornerColor.resize(cornerTotal * 3);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    const int32_t vi = indices[i];
                    if (vi >= 0 && (std::size_t)vi < flat.size()) {
                        cornerColor[i * 3]     = flat[(std::size_t)vi].r;
                        cornerColor[i * 3 + 1] = flat[(std::size_t)vi].g;
                        cornerColor[i * 3 + 2] = flat[(std::size_t)vi].b;
                    }
                }
            } else if (interp == Interpolation::Uniform && flat.size() == faceCount) {
                cornerColor.resize(cornerTotal * 3);
                std::size_t k = 0;
                for (std::size_t f = 0; f < faceCount; ++f) {
                    const int32_t c = counts[f];
                    if (c < 3) continue;
                    for (int32_t i = 0; i < c; ++i) {
                        cornerColor[k * 3]     = flat[f].r;
                        cornerColor[k * 3 + 1] = flat[f].g;
                        cornerColor[k * 3 + 2] = flat[f].b;
                        ++k;
                    }
                }
            } else if (flat.size() == cornerTotal) {
                cornerColor.resize(cornerTotal * 3);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerColor[i * 3]     = flat[i].r;
                    cornerColor[i * 3 + 1] = flat[i].g;
                    cornerColor[i * 3 + 2] = flat[i].b;
                }
            } else if (flat.size() == numVerts) {
                cornerColor.resize(cornerTotal * 3);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    const int32_t vi = indices[i];
                    if (vi >= 0 && (std::size_t)vi < flat.size()) {
                        cornerColor[i * 3]     = flat[(std::size_t)vi].r;
                        cornerColor[i * 3 + 1] = flat[(std::size_t)vi].g;
                        cornerColor[i * 3 + 2] = flat[(std::size_t)vi].b;
                    }
                }
            } else {
                // Constant (or a size we do not understand): replicate the first.
                cornerColor.resize(cornerTotal * 3);
                for (std::size_t i = 0; i < cornerTotal; ++i) {
                    cornerColor[i * 3]     = flat.front().r;
                    cornerColor[i * 3 + 1] = flat.front().g;
                    cornerColor[i * 3 + 2] = flat.front().b;
                }
            }
        }
    }

    mesh->faceCounts.clear();
    mesh->faceIndices.clear();
    if (!cornerUV.empty()) mesh->uvs.clear();
    if (!cornerColor.empty()) mesh->vertexColors.clear();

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
            if (!cornerColor.empty()) {
                const std::size_t ci = src + (std::size_t)i;
                mesh->vertexColors.push_back(cornerColor[ci * 3]);
                mesh->vertexColors.push_back(cornerColor[ci * 3 + 1]);
                mesh->vertexColors.push_back(cornerColor[ci * 3 + 2]);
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
    mesh->hasVertexColors = !mesh->vertexColors.empty();
    geoArchiveMatIdentity(mesh->transform);

    if (gm.orientation.get_value() == Orientation::LeftHanded) {
        reverseMeshWinding(*mesh);
    }
    return true;
}

// True when this prim or any descendant is a GeomMesh. Used to prune
// Material/Shader/camera/light subtrees, which are not part of the imported
// geometry hierarchy.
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

// Declared later (cameras/lights section); used here to tag light prims.
bool usdIsLightTypeName(const std::string& t);

// Collect camera / light prims (with full paths) for the Archive Contents
// tree. These are pruned from the geometry walk, so list them separately here.
void
usdCollectSceneObjectsRec(const Prim& prim, const std::string& parentPath,
                          std::vector<GeoArchiveSceneObject>* out)
{
    const std::string leaf = prim.element_name();
    const std::string type = prim.prim_type_name();
    const std::string name = leaf.empty() ? type : leaf;
    const std::string full = parentPath.empty() ? ("/" + name)
                                                : (parentPath + "/" + name);
    if (type == "Camera" || usdIsLightTypeName(type)) {
        GeoArchiveSceneObject o;
        o.path = full;
        o.name = name;
        o.type = type;
        out->push_back(o);
        return;
    }
    const std::vector<Prim>& kids = prim.children();
    for (std::size_t c = 0; c < kids.size(); ++c) {
        usdCollectSceneObjectsRec(kids[c], full, out);
    }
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
    std::string baseDir;   // directory of the USD file (texture resolution)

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
            // !resetXformStack! is rare; treated as a normal local (the parent
            // chain still composes). Note it for diagnostics.
            if (std::getenv("NATRON_DEBUG_GEOIO")) {
                std::fprintf(stderr, "[GEOIO-USD] prim '%s' has resetXformStack\n",
                             fullPath.c_str());
            }
        }

        const int thisIdx = (int)nodes->size();
        nodes->push_back(nd);

        if (gm) {
            MeshDataPtr meshPtr(new MeshData());
            if (usdBuildMesh(*gm, meshPtr.get(), tinyusdz::value::TimeCode::Default())) {
                GeoArchiveMeshData md;
                md.mesh = meshPtr;
                md.materialIndex = -1;
                if (stage) {
                    md.materialIndex = usdMaterialIndex(*stage, *gm, materials,
                                                       materialByPath, baseDir);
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

// --- animation time-range discovery ----------------------------------------

struct UsdAnimRange
{
    bool any = false;
    double mn = 0.0;
    double mx = 0.0;

    void add(double t)
    {
        if (!any) {
            any = true;
            mn = mx = t;
        } else {
            if (t < mn) mn = t;
            if (t > mx) mx = t;
        }
    }
};

// Add a TypedAttribute<Animatable<T>>'s time-sample times to the range.
template <typename T>
void
usdGatherAttrTimes(const tinyusdz::TypedAttribute<Animatable<T> >& a, UsdAnimRange* range)
{
    if (!a.authored() || a.is_blocked() || a.is_connection()) {
        return;
    }
    const nonstd::optional<Animatable<T> > pv = a.get_value();
    if (!pv || !pv.value().has_timesamples()) {
        return;
    }
    const std::vector<typename tinyusdz::TypedTimeSamples<T>::Sample>& samples =
        pv.value().get_timesamples().get_samples();
    for (std::size_t i = 0; i < samples.size(); ++i) {
        range->add(samples[i].t);
    }
}

// Add GeomPrimvar time-sample times to the range.
void
usdGatherPrimvarTimes(const GeomPrimvar& pv, UsdAnimRange* range)
{
    const tinyusdz::primvar::PrimVar& var = pv.get_attribute().get_var();
    if (!var.has_timesamples()) {
        return;
    }
    const std::vector<tinyusdz::value::TimeSamples::Sample>& samples =
        var.ts_raw().get_samples();
    for (std::size_t i = 0; i < samples.size(); ++i) {
        range->add(samples[i].t);
    }
}

// Recursively gather time-sample times from xformOps and mesh data.
void
usdGatherAnimRange(const Prim& prim, UsdAnimRange* range)
{
    const Xformable* xf = NULL;
    if (tinyusdz::CastToXformable(prim, &xf) && xf) {
        for (std::size_t i = 0; i < xf->xformOps.size(); ++i) {
            const nonstd::optional<tinyusdz::value::TimeSamples> ts =
                xf->xformOps[i].get_timesamples();
            if (ts) {
                const std::vector<tinyusdz::value::TimeSamples::Sample>& samples =
                    ts.value().get_samples();
                for (std::size_t s = 0; s < samples.size(); ++s) {
                    range->add(samples[s].t);
                }
            }
        }
    }

    if (const GeomMesh* gm = prim.as<GeomMesh>()) {
        usdGatherAttrTimes(gm->points, range);
        usdGatherAttrTimes(gm->faceVertexCounts, range);
        usdGatherAttrTimes(gm->faceVertexIndices, range);
        GeomPrimvar stPv;
        std::string pvErr;
        if (gm->get_primvar("st", &stPv, &pvErr) && stPv.has_value()) {
            usdGatherPrimvarTimes(stPv, range);
        }
    }

    const std::vector<Prim>& kids = prim.children();
    for (std::size_t c = 0; c < kids.size(); ++c) {
        usdGatherAnimRange(kids[c], range);
    }
}

// True when the attribute carries animated (time-sampled) data.
template <typename T>
bool
usdAttrAnimated(const tinyusdz::TypedAttribute<Animatable<T> >& a)
{
    if (!a.authored() || a.is_blocked() || a.is_connection()) {
        return false;
    }
    const nonstd::optional<Animatable<T> > pv = a.get_value();
    return pv && pv.value().has_timesamples();
}

// True when a geometry prim needs a per-frame payload rebuild (points or
// topology/UV animation). Xform-only animation is handled by the node locals.
bool
usdMeshPayloadAnimated(const GeomMesh& gm)
{
    if (usdAttrAnimated(gm.points) ||
        usdAttrAnimated(gm.faceVertexCounts) ||
        usdAttrAnimated(gm.faceVertexIndices)) {
        return true;
    }
    GeomPrimvar stPv;
    std::string pvErr;
    if (gm.get_primvar("st", &stPv, &pvErr) && stPv.has_value()) {
        if (stPv.get_attribute().get_var().has_timesamples()) {
            return true;
        }
    }
    return false;
}

} // anonymous namespace

// --- parsing ---------------------------------------------------------------

GeoArchiveResult
loadUsdArchiveImport(const std::string& path, void** outStage)
{
    GeoArchiveResult result;
    if (outStage) *outStage = NULL;

    tinyusdz::USDLoadOptions options;
    options.load_assets = false;      // no textures yet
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
    {
        const std::size_t slash = path.find_last_of("/\\");
        walk.baseDir = (slash == std::string::npos) ? std::string()
                                                    : path.substr(0, slash);
    }

    const std::vector<Prim>& roots = stage.root_prims();
    for (std::size_t i = 0; i < roots.size(); ++i) {
        walk.run(roots[i], -1, "");
    }
    // Cameras / lights for the Archive Contents tree (not geometry).
    for (std::size_t i = 0; i < roots.size(); ++i) {
        usdCollectSceneObjectsRec(roots[i], "", &result.sceneObjects);
    }

    if (result.meshes.empty() && skipped == 0) {
        result.error = "The USD file contains no GeomMesh prims";
        return result;
    }

    // Animation time range + Natron-seconds offset. The stage's time codes are
    // mapped through timeCodesPerSecond; the first sampled time code (or the
    // authored startTimeCode) becomes Natron's first frame. animTimeBegin
    // stores that offset in seconds so the evaluator rebuilds the time code.
    double tps = 24.0;
    if (stage.metas().timeCodesPerSecond.authored()) {
        const double v = stage.metas().timeCodesPerSecond.get_value();
        if (v > 1e-9) tps = v;
    }
    UsdAnimRange range;
    for (std::size_t i = 0; i < roots.size(); ++i) {
        usdGatherAnimRange(roots[i], &range);
    }
    if (range.any) {
        double startTC = range.mn;
        if (stage.metas().startTimeCode.authored()) {
            startTC = stage.metas().startTimeCode.get_value();
        }
        double endTC = range.mx;
        if (stage.metas().endTimeCode.authored()) {
            const double v = stage.metas().endTimeCode.get_value();
            if (std::isfinite(v)) endTC = v;
        }
        if (endTC < startTC) endTC = range.mx;
        result.animTimeBegin = startTC / tps;
        result.animTimeEnd = endTC / tps;
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO-USD] parse '%s': nodes=%d meshes=%d materials=%d "
                     "skippedMeshes=%d tps=%.3f anim=[%.4f..%.4f] rootMatrix=present\n",
                     path.c_str(), (int)result.nodes.size(),
                     (int)result.meshes.size(), (int)result.materials.size(), skipped,
                     tps, result.animTimeBegin, result.animTimeEnd);
    }

    // Hand the Stage to the caller (the archive node owns it and keeps it alive
    // for per-frame animation evaluation).
    if (outStage) {
        Stage* kept = new Stage();
        *kept = std::move(stage);
        *outStage = kept;
    }

    result.ok = true;
    return result;
}

// --- cameras & lights discovery --------------------------------------------

namespace {

// Fallback read of a scalar light input straight from the generic property
// map. Some light structs in the vendored tinyusdz do not wire every typed
// field (e.g. DistantLight::intensity comes back unauthored), but the raw
// `inputs:*` property is always present - the same workaround the DomeLight
// texture-file path already relies on.
template <typename L>
bool
usdLightFloatProp(const L* lt, const char* name, float* out)
{
    if (!lt) return false;
    std::map<std::string, Property>::const_iterator it = lt->props.find(name);
    if (it == lt->props.end()) return false;
    const Attribute& a = it->second.get_attribute();
    nonstd::optional<float> fv = a.get_value<float>();
    if (!fv) return false;
    *out = *fv;
    return true;
}

// Common UsdLux light inputs (color / intensity / exposure) live on both
// BoundableLight and NonboundableLight with identical member names - the
// concrete light structs derive from one of them, so this template reads them
// without caring which base a given prim uses.
template <typename L>
void
usdFillLightCommon(const L* lt, GeoArchiveLightData& l)
{
    if (!lt) return;
    tinyusdz::value::color3f col;
    if (usdStaticValue(lt->color, &col)) {
        l.color[0] = col.r;
        l.color[1] = col.g;
        l.color[2] = col.b;
    }
    float f = 0.f;
    if (usdLightFloatProp(lt, "inputs:intensity", &f)) l.intensity = f;
    else if (usdStaticValue(lt->intensity, &f)) l.intensity = f;
    if (usdLightFloatProp(lt, "inputs:exposure", &f)) l.exposure = f;
    else if (usdStaticValue(lt->exposure, &f)) l.exposure = f;
}

void
usdFillCamera(const tinyusdz::GeomCamera& cam, const std::string& name,
              const float world[16], double metersPerUnit,
              GeoArchiveCameraData& c)
{
    c.name = name;
    std::memcpy(c.world, world, sizeof(c.world));
    const double mpu = metersPerUnit > 1e-9 ? metersPerUnit : 1.0;

    float f = 0.f, ha = 0.f, va = 0.f;
    const bool af = usdStaticValue(cam.focalLength, &f) && f > 1e-9f;
    const bool ah = usdStaticValue(cam.horizontalAperture, &ha) && ha > 1e-9f;
    const bool av = usdStaticValue(cam.verticalAperture, &va) && va > 1e-9f;

    // UsdGeomCamera documents lens values in millimetres, but some exporters
    // write SCENE UNITS instead (e.g. this classroom USD: focal 0.25, hAp
    // 0.32, vAp 0.18 = metres). A sub-1.0 focal length is never a real mm
    // lens. Only the focal/aperture RATIO drives the angle of view, so instead
    // of scaling by metres (which yields absurd 250/320/180 mm numbers) we
    // re-express the lens on a standard 24.576 mm film back: the FOV is
    // identical and the numbers are realistic (classroom -> 19.2 / 24.576 /
    // 13.824 mm, i.e. a wide room lens, not a telephoto).
    if (af && f < 1.0f && ah && ha > 1e-6f) {
        const double ratioF = (double)f / (double)ha;
        const double ratioV = av ? ((double)va / (double)ha) : 0.5625;
        const double stdH = 24.576;
        c.hAperture = stdH;
        c.vAperture = stdH * ratioV;
        c.focalLength = stdH * ratioF;
    } else if (af && f < 1.0f) {
        // Aperture not authored: fall back to the node defaults + the ratio
        // is unknowable, so use a normal 50 mm lens.
        c.focalLength = 50.0;
        c.hAperture = 24.576;
        c.vAperture = 24.576 * 0.5625;
    } else {
        if (af) c.focalLength = f;
        if (ah) c.hAperture = ha;
        if (av) c.vAperture = va;
    }
    (void)mpu; // lens is unit-normalised above; clips still use it below

    // UsdGeomCamera aperture offsets are in the same units as the apertures.
    // Normalize them to fractions of the aperture (Natron's/Blender's lens
    // shift convention). The ratio is scale-invariant, so the raw values work
    // for both mm-authored and scene-unit-authored lenses.
    float offx = 0.f, offy = 0.f;
    if (!usdStaticValue(cam.horizontalApertureOffset, &offx)) offx = 0.f;
    if (!usdStaticValue(cam.verticalApertureOffset, &offy)) offy = 0.f;
    if (ah && ha > 1e-9f) c.shiftX = (double)offx / (double)ha;
    if (av && va > 1e-9f) c.shiftY = (double)offy / (double)va;
    // Blender's USD importer sets camera sensor_fit = HORIZONTAL.
    c.sensorFit = 1;

    // clippingRange is in scene units -> Natron world is metres (rootMatrix
    // already scales geometry by metersPerUnit).
    tinyusdz::value::float2 cr;
    cr[0] = 0.1f;
    cr[1] = 1000000.0f;
    if (usdStaticValue(cam.clippingRange, &cr)) {
        if (cr[0] > 0.0f) c.nearClip = (double)cr[0] * mpu;
        if (cr[1] > cr[0]) c.farClip = (double)cr[1] * mpu;
    }
    tinyusdz::GeomCamera::Projection proj = tinyusdz::GeomCamera::Projection::Perspective;
    if (usdStaticValue(cam.projection, &proj)) {
        c.orthographic = (proj == tinyusdz::GeomCamera::Projection::Orthographic);
    }
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO-USD-CAM] '%s' auth(f=%d ha=%d va=%d) raw f=%.6f "
                     "ha=%.6f va=%.6f -> mm f=%.2f ha=%.2f va=%.2f ortho=%d\n",
                     name.c_str(), (int)cam.focalLength.authored(),
                     (int)cam.horizontalAperture.authored(),
                     (int)cam.verticalAperture.authored(),
                     af ? f : -1.f, ah ? ha : -1.f, av ? va : -1.f,
                     c.focalLength, c.hAperture, c.vAperture,
                     (int)c.orthographic);
    }
}

void
usdFillLight(const Prim& prim, const std::string& name, const float world[16],
             const std::string& baseDir, GeoArchiveLightData& l)
{
    l.name = name;
    std::memcpy(l.world, world, sizeof(l.world));
    const std::string typeName = prim.prim_type_name();
    float f = 0.f;
    if (typeName == "RectLight") {
        l.kind = GEO_ARCHIVE_LIGHT_AREA;
        const tinyusdz::RectLight* p = prim.as<tinyusdz::RectLight>();
        if (p) {
            usdFillLightCommon(p, l);
            if (usdStaticValue(p->width, &f) && f > 1e-6f) l.width = f;
            if (usdStaticValue(p->height, &f) && f > 1e-6f) l.height = f;
        }
    } else if (typeName == "DistantLight") {
        l.kind = GEO_ARCHIVE_LIGHT_DISTANT;
        const tinyusdz::DistantLight* p = prim.as<tinyusdz::DistantLight>();
        if (p) {
            usdFillLightCommon(p, l);
            // UsdLux DistantLight.angle is the angular diameter in DEGREES
            // (default 0.53 = sun-like). Read it from the typed field, else the
            // generic property map, else the USD default.
            float angDeg = 0.53f;
            if (usdLightFloatProp(p, "inputs:angle", &f) && f > 0.0f) {
                angDeg = f;
            } else if (usdStaticValue(p->angle, &f) && f > 0.0f) {
                angDeg = f;
            }
            // Blender's USD importer treats DistantLight inputs:angle as the
            // sun's angular RADIUS: its Cycles light receives twice this value
            // (0.526 deg in the file -> 1.052 deg). Cycles' Light::angle is the
            // full angular diameter, so store 2*angle to reproduce Blender's
            // irradiance, which scales with the square of that diameter.
            l.angle = (double)angDeg * 2.0;
        }
    } else if (typeName == "DomeLight") {
        l.kind = GEO_ARCHIVE_LIGHT_DOME;
        if (const tinyusdz::DomeLight* p = prim.as<tinyusdz::DomeLight>()) {
            usdFillLightCommon(p, l);
            // HDRI environment texture (UsdLux DomeLight inputs:texture:file).
            std::string raw;
            if (!usdAssetPathValue(p->file, &raw)) {
                // This tinyusdz pin does not wire the asset into DomeLight::file
                // for every reader path; the generic property map still has it.
                std::map<std::string, Property>::const_iterator it =
                    p->props.find("inputs:texture:file");
                if (it != p->props.end()) {
                    const Attribute& a = it->second.get_attribute();
                    nonstd::optional<tinyusdz::value::AssetPath> av =
                        a.get_value<tinyusdz::value::AssetPath>();
                    if (av) raw = av->GetAssetPath();
                }
            }
            if (std::getenv("NATRON_DEBUG_GEOIO")) {
                std::fprintf(stderr,
                             "[GEOIO-USD-DOME] '%s' prop='%s'\n",
                             name.c_str(), raw.c_str());
            }
            if (!raw.empty()) {
                l.textureFile = usdResolveAssetPath(baseDir, raw);
            }
        }
    } else if (typeName == "DiskLight") {
        l.kind = GEO_ARCHIVE_LIGHT_POINT;
        const tinyusdz::DiskLight* p = prim.as<tinyusdz::DiskLight>();
        if (p) {
            usdFillLightCommon(p, l);
            if (usdStaticValue(p->radius, &f) && f > 1e-6f) l.radius = f;
        }
    } else if (typeName == "CylinderLight") {
        l.kind = GEO_ARCHIVE_LIGHT_POINT;
        const tinyusdz::CylinderLight* p = prim.as<tinyusdz::CylinderLight>();
        if (p) {
            usdFillLightCommon(p, l);
            if (usdStaticValue(p->radius, &f) && f > 1e-6f) l.radius = f;
            if (usdStaticValue(p->length, &f) && f > 1e-6f) l.length = f;
        }
    } else {
        // SphereLight and any other UsdLux prim (Geometry/Portal/Plugin) fall
        // back to a point light with the common inputs where reachable.
        l.kind = GEO_ARCHIVE_LIGHT_POINT;
        const tinyusdz::SphereLight* p = prim.as<tinyusdz::SphereLight>();
        if (p) {
            usdFillLightCommon(p, l);
            if (usdStaticValue(p->radius, &f) && f > 1e-6f) l.radius = f;
        }
    }
}

// UsdLux light prim type names. Detected by NAME rather than
// tinyusdz::IsLightPrim(prim): the vendored parser assigns RectLight the wrong
// internal type-id (it falls outside TYPE_ID_LUX_BEGIN..END), so the
// type-id range check misses it even though the prim_type_name is correct.
bool
usdIsLightTypeName(const std::string& t)
{
    return t == "SphereLight" || t == "DiskLight" || t == "RectLight" ||
           t == "CylinderLight" || t == "DistantLight" || t == "DomeLight" ||
           t == "GeometryLight" || t == "PortalLight" || t == "PluginLight";
}

// Depth-first walk composing each prim's rest world matrix as
// rootMatrix * local(root) * ... * local(prim) - the same chain arithmetic
// GeoArchiveRuntime::worldMatrixAt uses, so imported cameras/lights land
// exactly where the geometry imported by the same file sits.
struct UsdSceneObjWalk
{
    std::vector<GeoArchiveCameraData>* cameras;
    std::vector<GeoArchiveLightData>* lights;
    double metersPerUnit = 1.0;
    std::string baseDir;   // directory of the USD file (texture resolution)

    void run(const Prim& prim, const float parentWorld[16])
    {
        bool resetStack = false;
        const tinyusdz::value::matrix4d lm =
            tinyusdz::GetLocalTransform(prim, &resetStack);
        float local[16];
        usdMatToColumnMajor(lm, local);
        float world[16];
        geoArchiveMatMul(parentWorld, local, world);

        // element_name may be empty for some light structs in tinyusdz
        // (DistantLight); leave it empty and let ReadGeo synthesize a label.
        const std::string name = prim.element_name();
        const std::string typeName = prim.prim_type_name();

        if (std::getenv("NATRON_DEBUG_GEOIO")) {
            std::fprintf(stderr,
                         "[GEOIO-USD] prim name='%s' type='%s' isLight=%d\n",
                         name.c_str(), typeName.c_str(),
                         (int)usdIsLightTypeName(typeName));
        }

        if (cameras) {
            if (typeName == "Camera") {
                if (const tinyusdz::GeomCamera* cam =
                        prim.as<tinyusdz::GeomCamera>()) {
                    GeoArchiveCameraData c;
                    usdFillCamera(*cam, name, world, metersPerUnit, c);
                    cameras->push_back(c);
                }
            }
        }
        if (lights && usdIsLightTypeName(typeName)) {
            GeoArchiveLightData l;
            usdFillLight(prim, name, world, baseDir, l);
            lights->push_back(l);
        }

        const std::vector<Prim>& kids = prim.children();
        for (std::size_t c = 0; c < kids.size(); ++c) {
            run(kids[c], world);
        }
    }
};

} // anonymous namespace

bool
listUsdSceneObjects(const std::string& path,
                    std::vector<GeoArchiveCameraData>* cameras,
                    std::vector<GeoArchiveLightData>* lights,
                    std::string& err)
{
    err.clear();
    if (cameras) cameras->clear();
    if (lights) lights->clear();

    tinyusdz::USDLoadOptions options;
    options.load_assets = false;
    options.do_composition = false;
    options.max_memory_limit_in_mb = 16384;

    Stage stage;
    std::string warn;
    std::string parseErr;
    if (!tinyusdz::LoadUSDFromFile(path, &stage, &warn, &parseErr, options)) {
        err = "tinyusdz failed to parse the USD file";
        if (!parseErr.empty()) err += ": " + parseErr;
        else if (!warn.empty()) err += ": " + warn;
        return false;
    }

    float root[16];
    usdBuildRootMatrix(stage, root);

    UsdSceneObjWalk walk;
    walk.cameras = cameras;
    walk.lights = lights;
    {
        const std::size_t slash = path.find_last_of("/\\");
        walk.baseDir = (slash == std::string::npos) ? std::string()
                                                    : path.substr(0, slash);
    }
    walk.metersPerUnit = 1.0;
    if (stage.metas().metersPerUnit.authored()) {
        const double v = stage.metas().metersPerUnit.get_value();
        if (v > 1e-9) walk.metersPerUnit = v;
    }
    const std::vector<Prim>& roots = stage.root_prims();
    for (std::size_t i = 0; i < roots.size(); ++i) {
        walk.run(roots[i], root);
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr, "[GEOIO-USD] scene objects '%s': cameras=%d lights=%d\n",
                     path.c_str(), cameras ? (int)cameras->size() : 0,
                     lights ? (int)lights->size() : 0);
    }
    return true;
}

// --- frame evaluation ------------------------------------------------------

bool
evaluateUsdArchiveFrame(void* stagePtr,
                        const GeoArchiveResult& data,
                        double srcTime,
                        GeoArchiveFrameEval& out,
                        std::string& err,
                        const GeoArchiveMorphOverride* /*morphOverride*/)
{
    err.clear();

    const std::size_t nNodes = data.nodes.size();

    // Static USD: the archive already stores the rest local matrix and the
    // rest MeshData. Do NOT touch tinyusdz per node here: Stage::GetPrimAtPath
    // is a brute-force tree search, so the 60k+ node / 20k mesh Pavillon scene
    // spent minutes resolving paths that cannot change. This also mirrors the
    // no-stage evaluator below.
    if (data.animTimeEnd <= data.animTimeBegin) {
        out.nodeLocals.resize(nNodes * 16);
        for (std::size_t i = 0; i < nNodes; ++i) {
            std::memcpy(&out.nodeLocals[i * 16], data.nodes[i].localMatrix,
                        16 * sizeof(float));
        }
        out.deformed.resize(data.meshes.size());
        for (std::size_t m = 0; m < data.meshes.size(); ++m) {
            out.deformed[m] = data.meshes[m].mesh;
        }
        return true;
    }

    Stage* stage = (Stage*)stagePtr;

    // Rebuild the USD time code from Natron seconds: animTimeBegin holds the
    // effective first time code (in seconds), tps converts time codes to
    // seconds. t=first-frame => first sampled time code.
    double tps = 24.0;
    if (stage && stage->metas().timeCodesPerSecond.authored()) {
        const double v = stage->metas().timeCodesPerSecond.get_value();
        if (v > 1e-9) tps = v;
    }
    const double tc = (data.animTimeBegin + srcTime) * tps;

    out.nodeLocals.resize(nNodes * 16);
    for (std::size_t i = 0; i < nNodes; ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        float* local = &out.nodeLocals[i * 16];

        if (nd.isMesh) {
            // Mesh child entries are rigid: vertex deformation rides in the
            // mesh payload, the local stays identity.
            std::memcpy(local, nd.localMatrix, 16 * sizeof(float));
            continue;
        }

        bool evaluated = false;
        if (stage) {
            const Prim* prim = NULL;
            if (stage->find_prim_at_path(Path(nd.fullPath, ""), prim) && prim) {
                bool resetStack = false;
                const tinyusdz::value::matrix4d m = tinyusdz::GetLocalTransform(
                    *prim, &resetStack, tc,
                    tinyusdz::value::TimeSampleInterpolationType::Linear);
                usdMatToColumnMajor(m, local);
                evaluated = true;
            }
        }
        if (!evaluated) {
            std::memcpy(local, nd.localMatrix, 16 * sizeof(float));
        }
    }

    out.deformed.resize(data.meshes.size());
    // Owner lookup must be O(nodes), not O(meshes * nodes): large USD assets
    // routinely have tens of thousands of mesh nodes, and the old per-mesh
    // linear scan made the first frame take minutes.
    std::vector<int> meshOwner(data.meshes.size(), -1);
    for (std::size_t i = 0; i < nNodes; ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        if (nd.isMesh && nd.meshIndex >= 0 &&
            nd.meshIndex < (int)meshOwner.size() && meshOwner[nd.meshIndex] < 0) {
            meshOwner[nd.meshIndex] = (int)i;
        }
    }
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        const GeoArchiveMeshData& md = data.meshes[m];

        // Find the owning mesh node entry (its fullPath is the GeomMesh prim).
        const int owner = (m < meshOwner.size()) ? meshOwner[m] : -1;

        const GeomMesh* gm = NULL;
        if (stage && owner >= 0) {
            const Prim* prim = NULL;
            if (stage->find_prim_at_path(Path(data.nodes[owner].fullPath, ""), prim) &&
                prim) {
                gm = prim->as<GeomMesh>();
            }
        }

        if (!gm || !usdMeshPayloadAnimated(*gm)) {
            out.deformed[m] = md.mesh;
            continue;
        }

        // Structural/UV animation forces a full rebuild; a points-only change
        // of the same vertex count takes the fast path below.
        const bool topoAnim = usdAttrAnimated(gm->faceVertexCounts) ||
                              usdAttrAnimated(gm->faceVertexIndices);
        bool uvAnim = false;
        {
            GeomPrimvar stPv;
            std::string pvErr;
            if (gm->get_primvar("st", &stPv, &pvErr) && stPv.has_value()) {
                uvAnim = stPv.get_attribute().get_var().has_timesamples();
            }
        }

        const std::vector<tinyusdz::value::point3f> pts = gm->get_points(
            tc, tinyusdz::value::TimeSampleInterpolationType::Linear);

        if (!topoAnim && !uvAnim &&
            pts.size() == md.mesh->numVertices &&
            md.mesh->vertices.size() == pts.size() * 3) {
            // Fast path: same topology and UVs, only vertex positions move.
            // Copy the rest mesh so the face/UV/winding layout (and the
            // runtime's reverseWinding pass) is preserved.
            MeshDataPtr def(new MeshData(*md.mesh));
            for (std::size_t v = 0; v < pts.size(); ++v) {
                def->vertices[v * 3]     = pts[v].x;
                def->vertices[v * 3 + 1] = pts[v].y;
                def->vertices[v * 3 + 2] = pts[v].z;
            }
            out.deformed[m] = def;
        } else {
            // Topology / vertex count changed: rebuild from the prim at time.
            MeshDataPtr def(new MeshData());
            if (usdBuildMesh(*gm, def.get(), tc)) {
                if (data.reverseWinding) {
                    reverseMeshWinding(*def);
                }
                out.deformed[m] = def;
            } else {
                out.deformed[m] = md.mesh;
            }
        }
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        // Per-frame signature: node locals + deformed vertices. A moving
        // time-sampled transform or deforming points changes these between
        // frames, so a headless render at two frames proves the evaluator ran.
        double nodeSig = 0.0;
        double vertSig = 0.0;
        std::size_t vcount = 0;
        for (std::size_t i = 0; i < out.nodeLocals.size(); ++i) {
            nodeSig += (double)out.nodeLocals[i] * (double)(i + 1);
        }
        for (std::size_t m = 0; m < out.deformed.size(); ++m) {
            if (!out.deformed[m]) continue;
            const std::vector<float>& vv = out.deformed[m]->vertices;
            for (std::size_t k = 0; k < vv.size(); ++k) {
                vertSig += (double)vv[k] * (double)(k + 1);
            }
            vcount += vv.size();
        }
        std::fprintf(stderr,
                     "[GEOIO-USD-EVAL] srcTime=%.4f tc=%.4f nodeSig=%.6f "
                     "vertSig=%.6f verts=%llu\n",
                     srcTime, tc, nodeSig, vertSig,
                     (unsigned long long)vcount);
    }

    return true;
}

void
freeUsdStage(void* stage)
{
    delete (Stage*)stage;
}

NATRON_NAMESPACE_EXIT

#else // !NATRON_HAVE_USD

NATRON_NAMESPACE_ENTER

GeoArchiveResult
loadUsdArchiveImport(const std::string& /*path*/, void** outStage)
{
    if (outStage) *outStage = NULL;
    GeoArchiveResult result;
    result.error =
        "USD support was not built into this Natron binary (NATRON_HAVE_USD is off).";
    return result;
}

bool
evaluateUsdArchiveFrame(void* /*stage*/,
                        const GeoArchiveResult& data,
                        double /*srcTime*/,
                        GeoArchiveFrameEval& out,
                        std::string& err,
                        const GeoArchiveMorphOverride* /*morphOverride*/)
{
    err.clear();
    out.nodeLocals.resize(data.nodes.size() * 16);
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        geoArchiveMatIdentity(&out.nodeLocals[i * 16]);
    }
    out.deformed.resize(data.meshes.size());
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        out.deformed[m] = data.meshes[m].mesh;
    }
    return true;
}

void
freeUsdStage(void* /*stage*/)
{
}

bool
listUsdSceneObjects(const std::string& /*path*/,
                    std::vector<GeoArchiveCameraData>* cameras,
                    std::vector<GeoArchiveLightData>* lights,
                    std::string& err)
{
    if (cameras) cameras->clear();
    if (lights) lights->clear();
    err = "USD support was not built into this Natron binary (NATRON_HAVE_USD is off).";
    return false;
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_USD

