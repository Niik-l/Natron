/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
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

#include "ReadGeo.h"
#include "ReadGeoImport.h"
#include "RotationConventions.h"
#include "../DotUtils.h"

#include "../../NodeMetadata.h"
#include "../../NodeSerialization.h"
#include "../../KnobSerialization.h"

#include <algorithm>
#include <chrono>
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib> // strtol
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "../../AppInstance.h"
#include "../../ChoiceOption.h"
#include "../../CreateNodeArgs.h"
#include "../../Image.h"
#include "../../ImagePlaneDesc.h"
#include "../../KnobFile.h"
#include "../../KnobTypes.h"
#include "../../Node.h"
#include "../../Project.h"
#include "../../ViewIdx.h"
#include "Engine/Dev/Scene3D/CryptomatteKnobs.h"

#ifdef NATRON_HAVE_ALEMBIC
#include <Alembic/AbcGeom/All.h>
#include <Alembic/AbcCoreFactory/All.h>
#include <Alembic/AbcCoreOgawa/All.h>
#endif

NATRON_NAMESPACE_ENTER

// Extensions ReadGeo can really load, used as the File knob's dialog filters.
// Keep in sync with loadGeoFromFile() + GeoArchiveRuntime::loadFile() (and the
// optional-format compile gates). Bare suffixes: the dialog builds "*.%1".
static std::vector<std::string>
readGeoInputFileExtensions()
{
    std::vector<std::string> exts;
    exts.push_back("obj");
    exts.push_back("fbx");
    exts.push_back("glb");
    exts.push_back("gltf");
#ifdef NATRON_HAVE_USD
    exts.push_back("usd");
    exts.push_back("usda");
    exts.push_back("usdc");
    exts.push_back("usdz");
#endif
#ifdef NATRON_HAVE_ALEMBIC
    exts.push_back("abc");
#endif
    return exts;
}

#ifdef NATRON_HAVE_ALEMBIC
/**
 * @brief Recursively find all PolyMesh, SubD, and Points objects in the Alembic hierarchy.
 */
static void
findGeoRecursive(const Alembic::AbcGeom::IObject& obj,
                 const std::string& parentPath,
                 std::vector<std::string>& geoPaths)
{
    using namespace Alembic::AbcGeom;

    std::string fullPath = parentPath.empty() ? obj.getName() : (parentPath + "/" + obj.getName());

    if (IPolyMesh::matches(obj.getHeader()) ||
        ISubD::matches(obj.getHeader()) ||
        IPoints::matches(obj.getHeader())) {
        geoPaths.push_back(fullPath);
    }

    for (size_t i = 0; i < obj.getNumChildren(); ++i) {
        findGeoRecursive(obj.getChild(i), fullPath, geoPaths);
    }
}

/**
 * @brief Navigate from the top object to a child by slash-separated path.
 * Returns true if the object was found.
 */
static bool
navigateToObject(const Alembic::AbcGeom::IObject& top,
                 const std::string& path,
                 Alembic::AbcGeom::IObject& result)
{
    result = top;
    std::istringstream iss(path);
    std::string token;
    while (std::getline(iss, token, '/')) {
        if (token.empty()) {
            continue;
        }
        bool found = false;
        for (size_t i = 0; i < result.getNumChildren(); ++i) {
            if (result.getChild(i).getName() == token) {
                result = result.getChild(i);
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

/**
 * @brief Read mesh data from positions/faceIndices/faceCounts using raw float/int access.
 *
 * The critical fix: we treat position data as a raw float array rather than
 * accessing Imath::V3f members (x, y, z). This avoids crashes caused by
 * struct layout mismatches between Natron's Imath and Alembic's Imath.
 */
static void
readMeshArrays(const void* positionsRaw, size_t numVerts,
               const void* faceIndicesRaw, size_t numFaceIndices,
               const void* faceCountsRaw, size_t numFaces,
               MeshData* mesh)
{
    // -- Vertices: raw float access, 3 floats per vertex --
    const float* rawPos = reinterpret_cast<const float*>(positionsRaw);
    mesh->vertices.resize(numVerts * 3);
    mesh->numVertices = numVerts;
    std::memcpy(mesh->vertices.data(), rawPos, numVerts * 3 * sizeof(float));

    // -- Face indices: raw int32_t access --
    const int32_t* rawIdx = reinterpret_cast<const int32_t*>(faceIndicesRaw);
    mesh->faceIndices.resize(numFaceIndices);
    for (size_t i = 0; i < numFaceIndices; ++i) {
        mesh->faceIndices[i] = static_cast<int>(rawIdx[i]);
    }

    // -- Face counts: raw int32_t access --
    const int32_t* rawCnt = reinterpret_cast<const int32_t*>(faceCountsRaw);
    mesh->faceCounts.resize(numFaces);
    mesh->numFaces = numFaces;
    for (size_t i = 0; i < numFaces; ++i) {
        mesh->faceCounts[i] = static_cast<int>(rawCnt[i]);
    }

    // -- Build edge indices for wireframe rendering --
    // Fully guarded: malformed samples (RealFlow stitched exports can carry
    // inconsistent faceCounts/faceIndices per sample) must not walk off the
    // arrays — off+count is bounds-checked against numFaceIndices and vertex
    // indices against numVerts. Same rules as importBuildEdgeIndices.
    mesh->edgeIndices.clear();
    mesh->edgeIndices.reserve(numFaceIndices * 2); // upper bound
    size_t idxOffset = 0;
    for (size_t f = 0; f < numFaces; ++f) {
        int count = static_cast<int>(rawCnt[f]);
        if (count < 2 || idxOffset + (size_t)count > numFaceIndices) {
            idxOffset += (size_t)std::max(0, count);
            continue;
        }
        for (int v = 0; v < count; ++v) {
            const int a = static_cast<int>(rawIdx[idxOffset + v]);
            const int b = static_cast<int>(rawIdx[idxOffset + ((v + 1) % count)]);
            if (a >= 0 && (size_t)a < numVerts && b >= 0 && (size_t)b < numVerts) {
                mesh->edgeIndices.push_back(a);
                mesh->edgeIndices.push_back(b);
            }
        }
        idxOffset += count;
    }
}

/**
 * @brief Read Xform matrix from a sample, storing as column-major float[16] for OpenGL.
 * Uses raw double access to avoid Imath M44d struct layout issues.
 */
static void
readXformMatrix(const Alembic::AbcGeom::IXformSchema& xSchema,
                size_t sampleIndex,
                float outMatrix[16])
{
    using namespace Alembic::AbcGeom;
    ISampleSelector sel(static_cast<Alembic::AbcCoreAbstract::index_t>(sampleIndex));
    XformSample xSample;
    xSchema.get(xSample, sel);

    // getMatrix() returns Imath::M44d -- 16 doubles in row-major order.
    // Access the raw doubles to avoid struct layout dependency.
    Imath::M44d matrix = xSample.getMatrix();
    const double* rawMat = reinterpret_cast<const double*>(&matrix);

    // Transpose from Imath row-major to OpenGL column-major:
    // GL[col*4+row] = Imath[row*4+col]
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            outMatrix[c * 4 + r] = static_cast<float>(rawMat[r * 4 + c]);
        }
    }
}

// Time-based variant (nearest sample) — composing ancestor xform levels
// whose sampling differs from the direct parent's.
static void
readXformMatrixAtTime(const Alembic::AbcGeom::IXformSchema& xSchema,
                      double time, float outMatrix[16])
{
    using namespace Alembic::AbcGeom;
    ISampleSelector sel(time);
    XformSample xSample;
    xSchema.get(xSample, sel);

    Imath::M44d matrix = xSample.getMatrix();
    const double* rawMat = reinterpret_cast<const double*>(&matrix);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            outMatrix[c * 4 + r] = static_cast<float>(rawMat[r * 4 + c]);
        }
    }
}

// out = out * m (column-major 4x4) — right-multiply the next chain level.
static void
xformMulRight(const float m[16], float out[16])
{
    float r[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += out[k * 4 + row] * m[col * 4 + k];
            }
            r[col * 4 + row] = sum;
        }
    }
    std::memcpy(out, r, sizeof(r));
}

// Compose the mesh's FULL ancestor xform chain (topmost .. direct parent)
// into outMatrix: world = M_top * ... * M_parent. Multi-emit composes the
// whole chain (getSceneNodeAt folds ancestors), so the single-mesh mode
// must too — with only the direct parent, deep hierarchies (RealFlow
// exports with root xforms) land in a different place per mode.
// `time` is the parent sample's own time — every level samples nearest to
// it, so animated ancestors track the parent's samples and single-sample
// (static) levels return their only matrix.
static void
composeAbcXformChain(const std::vector<Alembic::AbcGeom::IObject>& xfChain,
                     double time, float outMatrix[16])
{
    using namespace Alembic::AbcGeom;
    for (int i = 0; i < 16; ++i) outMatrix[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    if (xfChain.empty()) return;

    std::vector<IXformSchema> levels;
    levels.reserve(xfChain.size());
    for (std::size_t i = 0; i < xfChain.size(); ++i) {
        IXform xf(xfChain[i], Alembic::Abc::kWrapExisting);
        IXformSchema ls = xf.getSchema();
        if (ls.getNumSamples() == 0) continue;
        levels.push_back(ls);
    }

    float m[16];
    // Topmost first (right-multiplies accumulate toward the direct parent).
    for (std::size_t li = levels.size(); li-- > 0; ) {
        readXformMatrixAtTime(levels[li], time, m);
        xformMulRight(m, outMatrix);
    }
}

/**
 * @brief Copy a mesh schema's UV param (PolyMesh/SubD) into out->uvs when
 * present (per u,v pair). Shares the raw-float policy of readMeshArrays.
 *
 * Indexed UVs are expanded MANUALLY with a per-index bounds check instead of
 * calling getExpanded: RealFlow stitched-mesh exports grow the topology every
 * sample and their per-sample UV index arrays can reference past the value
 * array — Alembic's getExpanded trusts the indices and reads out of bounds
 * (access violation; observed crashing liquid.abc's load ~1 run in 2). Bad
 * indices expand to (0,0).
 */
static void
readAlembicUvParamSel(const Alembic::AbcGeom::IV2fGeomParam& uvParam,
                      const Alembic::Abc::ISampleSelector& ss, MeshData* mesh)
{
    Alembic::AbcGeom::IV2fGeomParam::Sample uvSample;
    if (uvParam.isIndexed()) {
        // Manual expansion with a per-index bounds check — getExpanded trusts
        // the index array blindly and reads out of bounds when a sample's UV
        // indices reference past the value array (RealFlow stitched exports
        // grow the topology every sample). Bad indices expand to (0,0).
        uvParam.getIndexed(uvSample, ss);
        const Alembic::Abc::V2fArraySamplePtr& uvVals = uvSample.getVals();
        const Alembic::Abc::UInt32ArraySamplePtr uvIdxs = uvSample.getIndices();
        if (!uvVals || uvVals->size() == 0 || !uvIdxs || uvIdxs->size() == 0) {
            return;
        }
        const uint32_t* rawIdx = uvIdxs->get();
        const size_t nIdx = uvIdxs->size();
        const float* rawVals = reinterpret_cast<const float*>(uvVals->get());
        const size_t nVals = uvVals->size();
        mesh->uvs.resize(nIdx * 2);
        for (size_t i = 0; i < nIdx; ++i) {
            const uint32_t j = rawIdx[i];
            if (j < nVals) {
                mesh->uvs[i * 2]     = rawVals[j * 2];
                mesh->uvs[i * 2 + 1] = rawVals[j * 2 + 1];
            } else {
                mesh->uvs[i * 2]     = 0.f;
                mesh->uvs[i * 2 + 1] = 0.f;
            }
        }
    } else {
        uvParam.getExpanded(uvSample, ss);
        const Alembic::Abc::V2fArraySamplePtr& uvVals = uvSample.getVals();
        if (!uvVals || uvVals->size() == 0) {
            return;
        }
        const size_t numUVs = uvVals->size();
        const float* rawUV = reinterpret_cast<const float*>(uvVals->get());
        mesh->uvs.resize(numUVs * 2);
        std::memcpy(mesh->uvs.data(), rawUV, numUVs * 2 * sizeof(float));
    }
    mesh->hasUVs = true;
}

static void
readAlembicUvParam(const Alembic::AbcGeom::IV2fGeomParam& uvParam, MeshData* mesh)
{
    readAlembicUvParamSel(uvParam, Alembic::Abc::ISampleSelector(), mesh);
}
#endif // NATRON_HAVE_ALEMBIC

// --- Object-hierarchy (multi-emit) helpers -----------------------------------
// Ported from ReadGeoArchive.cpp; the per-entry material ADAPTER type is
// deliberately distinct from ReadGeoArchive's EntryMaterialProvider (each
// node's TU owns its own adapter; consumers only ever hold MaterialProvider*).

namespace {

// One entry's FILE material snapshot exposed as a MaterialProvider (identical
// field mapping to ReadGeoArchive's EntryMaterialProvider).
struct RGEntryMaterialAdapter : public MaterialProvider
{
    std::shared_ptr<const GeoImportMaterial> mat;

    explicit RGEntryMaterialAdapter(const GeoImportMaterial& m)
        : mat(std::make_shared<const GeoImportMaterial>(m)) {}

    void getMaterialBaseColor(double, double& r, double& g, double& b) const OVERRIDE
    { r = mat->baseColor[0]; g = mat->baseColor[1]; b = mat->baseColor[2]; }
    double getMaterialRoughness(double) const OVERRIDE { return mat->roughness; }
    double getMaterialMetallic(double) const OVERRIDE { return mat->metallic; }
    double getMaterialSpecular(double) const OVERRIDE { return mat->specular; }
    void getMaterialEmission(double, double& r, double& g, double& b, double& strength) const OVERRIDE
    { r = mat->emission[0]; g = mat->emission[1]; b = mat->emission[2]; strength = mat->emissionStrength; }
    double getMaterialTransmission(double) const OVERRIDE { return mat->transmission; }
    double getMaterialIOR(double) const OVERRIDE { return mat->ior; }
    std::string getMaterialTextureFile() const OVERRIDE { return mat->diffuseMapPath; }
    std::string getMaterialName() const OVERRIDE { return mat->name; }
    std::string getMaterialRoughnessMapFile() const OVERRIDE { return mat->metallicRoughnessMapPath; }
    std::string getMaterialMetallicMapFile() const OVERRIDE
    { return mat->ormMetallicEnabled ? mat->metallicRoughnessMapPath : std::string(); }
    int getMaterialRoughnessMapChannel() const OVERRIDE { return mat->roughnessMapChannel; }
    int getMaterialMetallicMapChannel() const OVERRIDE { return mat->metallicMapChannel; }
    std::string getMaterialNormalMapFile() const OVERRIDE { return mat->normalMapPath; }
    std::string getMaterialOpacityMapFile() const OVERRIDE { return mat->opacityMapPath; }
    double getMaterialOpacity(double) const OVERRIDE { return mat->opacity; }
    bool getMaterialTextureUsesAlpha() const OVERRIDE { return mat->textureUsesAlpha; }
    bool getMaterialBaseColorFromVertexColor() const OVERRIDE { return mat->baseColorFromVertexColor; }
    std::string getMaterialDiffuseColorspace() const OVERRIDE { return "sRGB"; }
};

// The single-mode (merged) merged-slot provider: the file material's maps /
// face colors with the node's Material-tab scalars layered on top WHEN the
// knob mirror has diverged from the file material (the check is live, so a
// knob drag takes over and dragging back to the file values restores the
// file-faithful look). Without this the Material tab was inert in one-mesh
// mode for material-bearing files: every slot shader bound the file's raw
// scalars and the knobs only reached faces without a file material (slot 0).
// Scalars (base color, roughness, metallic, specular, transmission, ior) key
// off the scalar divergence ONLY; the diffuse texture keys off its OWN knob
// (a scalar drag must not touch the per-slot textures — the knob mirror
// holds just the ACTIVE part's texture, so a global texture swap would paint
// every slot with it). The mirror seeds both groups from the file at load,
// so the default state matches the file byte-for-byte and only a user edit
// changes the render.
struct RGMergedSlotMaterialAdapter : public MaterialProvider
{
    RGEntryMaterialAdapter file;
    const ReadGeo* node;

    RGMergedSlotMaterialAdapter(const GeoImportMaterial& m, const ReadGeo* n)
        : file(m), node(n) {}

    bool live(double time) const { return node && node->materialKnobsOverrideActive(time); }
    bool texLive() const { return node && node->textureKnobOverrideActive(); }

    // The slot stays the file's material for Cryptomatte even while the node knobs retint it.
    std::string getMaterialName() const OVERRIDE { return file.getMaterialName(); }

    void getMaterialBaseColor(double time, double& r, double& g, double& b) const OVERRIDE
    {
        if (live(time)) { node->getMaterialBaseColor(time, r, g, b); return; }
        file.getMaterialBaseColor(time, r, g, b);
    }
    double getMaterialRoughness(double time) const OVERRIDE
    { return live(time) ? node->getMaterialRoughness(time) : file.getMaterialRoughness(time); }
    double getMaterialMetallic(double time) const OVERRIDE
    { return live(time) ? node->getMaterialMetallic(time) : file.getMaterialMetallic(time); }
    double getMaterialSpecular(double time) const OVERRIDE
    { return live(time) ? node->getMaterialSpecular(time) : file.getMaterialSpecular(time); }
    void getMaterialEmission(double time, double& r, double& g, double& b, double& strength) const OVERRIDE
    { file.getMaterialEmission(time, r, g, b, strength); }   // no node knob mirror — file only
    double getMaterialTransmission(double time) const OVERRIDE
    { return live(time) ? node->getMaterialTransmission(time) : file.getMaterialTransmission(time); }
    double getMaterialIOR(double time) const OVERRIDE
    { return live(time) ? node->getMaterialIOR(time) : file.getMaterialIOR(time); }
    std::string getMaterialTextureFile() const OVERRIDE
    { return texLive() ? node->getMaterialTextureFile() : file.getMaterialTextureFile(); }
    std::string getMaterialRoughnessMapFile() const OVERRIDE { return file.getMaterialRoughnessMapFile(); }
    std::string getMaterialMetallicMapFile() const OVERRIDE { return file.getMaterialMetallicMapFile(); }
    int getMaterialRoughnessMapChannel() const OVERRIDE { return file.getMaterialRoughnessMapChannel(); }
    int getMaterialMetallicMapChannel() const OVERRIDE { return file.getMaterialMetallicMapChannel(); }
    std::string getMaterialNormalMapFile() const OVERRIDE { return file.getMaterialNormalMapFile(); }
    std::string getMaterialOpacityMapFile() const OVERRIDE { return file.getMaterialOpacityMapFile(); }
    double getMaterialOpacity(double time) const OVERRIDE { return file.getMaterialOpacity(time); }
    bool getMaterialTextureUsesAlpha() const OVERRIDE { return file.getMaterialTextureUsesAlpha(); }
    bool getMaterialBaseColorFromVertexColor() const OVERRIDE { return file.getMaterialBaseColorFromVertexColor(); }
    std::string getMaterialDiffuseColorspace() const OVERRIDE { return file.getMaterialDiffuseColorspace(); }
};

// Simple glob match: '*' matches any substring (mirror of ReadGeoArchive's
// arcGlobMatch — internal linkage in each TU's anonymous namespace).
bool
rgGlobMatch(const std::string& pattern, const std::string& text)
{
    if (pattern.empty()) return true;
    const int m = (int)pattern.size();
    const int n = (int)text.size();
    std::vector<std::vector<char>> dp(m + 1, std::vector<char>(n + 1, 0));
    dp[0][0] = 1;
    for (int i = 1; i <= m; ++i) {
        if (pattern[i - 1] == '*') dp[i][0] = dp[i - 1][0];
    }
    for (int i = 1; i <= m; ++i) {
        for (int j = 1; j <= n; ++j) {
            if (pattern[i - 1] == '*') {
                dp[i][j] = (char)(dp[i - 1][j] || dp[i][j - 1]);
            } else {
                dp[i][j] = (char)(pattern[i - 1] == text[j - 1] && dp[i - 1][j - 1]);
            }
        }
    }
    return dp[m][n] != 0;
}

// Copy a file material's fields onto a fresh Material3D's knobs (ported from
// ReadGeoArchive: the knob script names are identical on both nodes).
// Includes the glTF PBR maps the file carries (metallicRoughness →
// roughness+metallic, normal).
void
setRebuildMaterialKnobs(NodePtr matNode, const GeoImportMaterial& m)
{
    if (KnobIPtr k = matNode->getKnobByName("baseColor")) {
        if (KnobColorPtr c = std::dynamic_pointer_cast<KnobColor>(k)) {
            c->setValue(m.baseColor[0], ViewSpec::all(), 0);
            c->setValue(m.baseColor[1], ViewSpec::all(), 1);
            c->setValue(m.baseColor[2], ViewSpec::all(), 2);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("roughness")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.roughness);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("metallic")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.metallic);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("specular")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.specular);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("emissionColor")) {
        if (KnobColorPtr c = std::dynamic_pointer_cast<KnobColor>(k)) {
            c->setValue(m.emission[0], ViewSpec::all(), 0);
            c->setValue(m.emission[1], ViewSpec::all(), 1);
            c->setValue(m.emission[2], ViewSpec::all(), 2);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("emissionStrength")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.emissionStrength);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("transmission")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.transmission);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("ior")) {
        if (KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k)) {
            d->setValue(m.ior);
        }
    }
    if (KnobIPtr k = matNode->getKnobByName("textureFile")) {
        if (KnobFilePtr f = std::dynamic_pointer_cast<KnobFile>(k)) {
            f->setValue(m.diffuseMapPath);
        }
    }
    auto setFileKnob = [&matNode](const char* name, const std::string& path) {
        if (path.empty() || !matNode) {
            return;
        }
        if (KnobIPtr k = matNode->getKnobByName(name)) {
            if (KnobFilePtr f = std::dynamic_pointer_cast<KnobFile>(k)) {
                f->setValue(path);
            }
        }
    };
    setFileKnob("roughnessMapFile", m.metallicRoughnessMapPath);
    setFileKnob("metallicMapFile",
                m.ormMetallicEnabled ? m.metallicRoughnessMapPath : std::string());
    setFileKnob("normalMapFile", m.normalMapPath);
    setFileKnob("opacityMapFile", m.opacityMapPath);
    // glTF BLEND/MASK materials: tick the albedo's own alpha so the rebuilt
    // Material3D keeps the cutout 1:1.
    if (m.textureUsesAlpha && matNode) {
        if (KnobIPtr k = matNode->getKnobByName("textureUsesAlpha")) {
            if (KnobBoolPtr b = std::dynamic_pointer_cast<KnobBool>(k)) {
                b->setValue(true);
            }
        }
    }
    // Texture colorspaces: the entry adapters hardcode "sRGB" for both (a
    // fresh Material3D's defaults are the first sRGB-ish entry of the OCIO
    // config, which Cycles decodes differently) — select the exact "sRGB"
    // entry when it exists.
    auto setSpace = [](const KnobIPtr& k) -> bool {
        KnobChoicePtr c = std::dynamic_pointer_cast<KnobChoice>(k);
        if (!c) {
            return false;
        }
        const std::vector<ChoiceOption> entries = c->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == "sRGB") {
                c->setValue((int)i);
                return true;
            }
        }
        return false;
    };
    if (KnobIPtr k = matNode->getKnobByName("diffuseColorspace")) {
        setSpace(k);
    }
    if (KnobIPtr k = matNode->getKnobByName("emissionColorspace")) {
        setSpace(k);
    }
}

} // anonymous namespace

#ifdef NATRON_HAVE_ALEMBIC
// One cached entry per IXform or IPolyMesh in the abc archive (the
// ReadAlembicArchive::ArchiveEntry model). A struct at namespace scope (not
// anonymous) so the header's private members can store containers of it.
struct RgAbcEntry
{
    std::string fullPath;            // "/Camera01Trackers/Tracker1"
    std::string name;                // leaf name, "Tracker1"
    int parentIndex = -1;            // index into the entries vector; -1 if archive-root
    bool isMesh = false;             // true => IPolyMesh, false => IXform (locator)

    // Sample data for xforms. Empty for meshes.
    std::vector<double> sampleTimes;
    std::vector<Imath::M44d> sampleMatrices;

    // Mesh geometry (rest/sample-0 payload); mesh->vertices holds the
    // CURRENT-frame positions mutated in place by rgAbcMeshAt.
    MeshDataPtr meshData;

    bool hasAnimatedVerts = false;
    std::vector<double> vertexSampleTimes;
    std::vector<std::vector<float>> vertexSamples;

    // Varying-topology meshes (RealFlow stitched exports grow the particle
    // mesh every sample): positions AND topology change per sample, so the
    // in-place mutation rule above cannot apply. Each sample carries a full
    // standalone payload; rgAbcMeshAt serves the nearest sample's payload
    // directly (no interpolation across topology changes — the same model as
    // the single-mesh path's abcVaryingSamples pre-load).
    bool hasVaryingTopology = false;
    std::vector<MeshDataPtr> varyingSamples;
};

// Per-frame parse result for an abc one-file-per-frame sequence (multi-emit):
// a standalone entry list (each frame file is complete) + its sampled fps.
struct RgAbcFrame
{
    std::vector<RgAbcEntry> entries;
    double sourceFps = 0.0;
};
#endif // NATRON_HAVE_ALEMBIC


struct ReadGeoPrivate
{
    SubdivisionKnobs subdKnobs;   // Subdivision (Cycles) group

    KnobFileWPtr filePath;
    KnobChoiceWPtr objectPath;
    KnobButtonWPtr reloadBtn;
    // USD cameras/lights import (same row as Reload). Only meaningful for USD
    // files; the handler re-scans the file and spawns the matching 3D nodes.
    KnobButtonWPtr importCamerasBtn;
    KnobButtonWPtr importLightsBtn;
    KnobBoolWPtr reverseNormals;
    KnobStringWPtr info;

    // --- Object-hierarchy mode ("Output Single Mesh" OFF) ---
    // The mode switch itself. ON (default) = the classic single-mesh ReadGeo;
    // OFF = multi-emit hierarchy through the ArchiveProvider accessors (the
    // ReadGeoArchive behavior). Both modes share File-page machinery below.
    KnobBoolWPtr outputSingleMesh;
    // Multi-only knobs (ported from ReadGeoArchive::initializeKnobs):
    KnobButtonWPtr rebuildMaterialsBtn;
    KnobStringWPtr objectFilter;
    KnobBoolWPtr includeMeshes;
    KnobBoolWPtr showBBox;
    KnobIntWPtr frameOffset;
    KnobDoubleWPtr fpsKnob;
    KnobStringWPtr excludedPaths;
    KnobChoiceWPtr rotationPivot;
    // Display page (multi-only; Viewport3D::drawTransformNode reads by name):
    KnobBoolWPtr showLocators;
    KnobDoubleWPtr locatorSize;
    // Per-frame parsed sequence runtimes (sequence mode). Guarded by
    // _meshMutex like rt.
    GeoSequenceLruCache<GeoArchiveRuntime> seqRt{72};
    // Entry indices exposed to SceneGraph (full-node indices into
    // rt.data.nodes), and the per-entry material adapters keyed by FULL node
    // index. Guarded by _meshMutex (loaded under it; read on render threads).
    std::vector<int> visible;
    mutable std::map<int, std::shared_ptr<RGEntryMaterialAdapter>> entryMaterials;
    // Prototype-mesh materials for native instancers, keyed by ARCHIVE MESH
    // INDEX (prototype meshes have no node entry). Same lock as above.
    mutable std::map<int, std::shared_ptr<RGEntryMaterialAdapter>> meshMaterials;

    // Single-mode merged mesh per-face file materials (the Cycles consumer):
    // distinct material indices of the last merged build (first-use order —
    // getMergedMaterialProvider's index space) + the cached provider
    // adapters. Guarded by _meshMutex (written in buildSceneMesh / loaders).
    std::vector<int> mergedMaterialList;
    mutable std::vector<std::shared_ptr<MaterialProvider>>
        mergedMaterialAdapters;

    // Transform
    KnobDoubleWPtr translateX, translateY, translateZ;
    KnobDoubleWPtr rotateX, rotateY, rotateZ;
    KnobDoubleWPtr scaleX, scaleY, scaleZ;
    KnobDoubleWPtr uniformScale;

    std::vector<std::string> geoPaths;
    std::string loadedFilePath;
    std::string loadedObjectPath;

    // Material
    KnobColorWPtr baseColor;
    KnobDoubleWPtr roughness, metallic, specular;
    KnobColorWPtr emissionColor;
    KnobDoubleWPtr emissionStrength;
    KnobDoubleWPtr transmission, ior;
    KnobFileWPtr textureFile;
    KnobChoiceWPtr diffuseColorspace;

    // Static-frame controls for animated scene files (glTF/FBX; also applies
    // to .abc sampling) — "show static frame X":
    KnobBoolWPtr freezeAtFrame;
    KnobIntWPtr freezeFrame;
    // Single-part selection: bake the part's evaluated world matrix into the
    // vertices instead of carrying it in MeshData::transform.
    KnobBoolWPtr bakeTransforms;

    // --- File sequence (one file per frame) ---
    // Driven by the file dialog's Sequence:/File: combo (Read-node practice):
    // Sequence: stores a '#' pattern (".../liquid_#####.abc") and each
    // timeline frame evaluates the file numbered like it; File: stores a
    // literal path and the file loads alone (static). Max Cached Frames
    // bounds the per-frame mesh LRU.
    KnobIntPtr cacheFramesKnob;
    // Sequence state (valid when isSequence). Frames keep the FILES' numbers
    // on the timeline (frame N -> the file numbered N; held at ends/gaps).
    GeoSequenceInfo seq;
    // Built meshes of the visited sequence frames, LRU-bounded. Consulted and
    // filled under _meshMutex (loads are GUI-thread, getMeshData serialises).
    mutable GeoSequenceLruCache<MeshData> frameCache{72};

    // --- Morph Weights (glTF shape keys / FBX blend shapes) ---
    // Per-target user weights. The morphW<i> knobs are created dynamically at
    // load (one per distinct morph-set target) and removed when the file
    // changes; morphNames serializes the ordered target list so
    // onKnobsAboutToBeLoaded can recreate the knobs BEFORE loadKnobs and the
    // saved values/keyframes restore by name. useFileMorphWeights off =
    // the knobs drive every set that has knobs (via rt.morphOverrideWeights).
    KnobPageWPtr filePage;
    KnobBoolWPtr useFileMorphWeights;
    KnobStringWPtr morphNames;
    std::vector<KnobDoubleWPtr> morphWeightKnobs;
    std::vector<int> morphKnobSetIds;     // parallel: knob i -> morph set id
    std::vector<int> morphKnobTargetIdx;  // parallel: knob i -> target index

    // Re-entrancy guard: prevents recursive knobChanged calls
    // when we programmatically update knobs during loading.
    bool isLoading = false;

    // Re-entrancy guard for the Re-build Materials button (a second trigger
    // while the batch is on the stack must not double-build).
    bool rebuildBusy = false;

    // Scene formats (glTF/FBX) read through the shared archive runtime — the
    // same parse + per-frame evaluation machinery ReadGeoArchive uses. Guarded
    // by _meshMutex (loadGeoFromFile and getMeshData both take it).
    GeoArchiveRuntime rt;
    bool sceneLoaded = false;
    std::vector<int> meshEntries;         // indices into rt.data.nodes (isMesh)
    std::vector<std::string> partLabels;  // Object dropdown labels

    // Built merged/single meshes, keyed by (frame key, Object selection,
    // Bake Transforms). Cleared on load and on freeze/bake knob changes.
    mutable std::map<std::tuple<int, int, bool>, MeshDataPtr> builtCache;

    // Cached Xform data for animated transforms
    bool hasAnimatedXform = false;
    size_t numXformSamples = 0;
    std::vector<float> xformMatrices; // numXformSamples * 16 floats (column-major)

    // Cached vertex samples for animated (deforming) meshes — populated by
    // loadAlembicGeo when the .abc has more than one PolyMesh / SubD sample
    // (e.g. a morphing terrain or animated character mesh). Pre-loaded into
    // memory at file-load time so per-frame fetches are a cheap memcpy.
    // Topology (faceIndices / faceCounts) is assumed constant across samples
    // — true for the typical exporter (Maya / Blender / Houdini Alembic).
    bool hasAnimatedVerts = false;
    size_t numVertexSamples = 0;
    std::vector<std::vector<float>> vertexSamples; // each: numVerts * 3 floats

    // Varying-topology payloads (e.g. RealFlow stitched particle meshes whose
    // POSITION array grows every sample): when the samples' vertex counts do
    // not all match sample 0, the loader pre-loads ONE FULL MeshData per
    // sample instead of the lerp-friendly arrays. Served per frame by
    // nearest-sample lookup (vertex lerp is impossible across a topology
    // boundary). Guarded by _meshMutex like the rest of the load state.
    bool abcVaryingTopology = false;
    std::vector<MeshDataPtr> abcVaryingSamples;

    // --- Alembic multi-emit (Output Single Mesh OFF, .abc file) ---
    // The rgAbc* engine state (see the RgAbcEntry model at parseObj's side):
    // parsed entry list + the visible filter. Guarded by _meshMutex like
    // rt / visible above.
    std::vector<RgAbcEntry> abcEntries;
    std::vector<int> abcVisible;
    double abcSourceFps = 0.0;
    bool abcLoaded = false;
    // Per-frame parsed engines for an abc one-file-per-frame sequence in
    // multi-emit mode (the seqRt rule: standalone frame files; LRU-bounded).
    mutable GeoSequenceLruCache<RgAbcFrame> abcSeqRt{72};
};


// ---------------------------------------------------------------------------
// Construction / Description
// ---------------------------------------------------------------------------

ReadGeo::ReadGeo(NodePtr node)
    : EffectInstance(node)
    , _imp(new ReadGeoPrivate())
{
    setSupportsRenderScaleMaybe(eSupportsNo);
}

ReadGeo::~ReadGeo()
{
}

std::string
ReadGeo::getPluginDescription() const
{
    return tr(
#ifdef NATRON_HAVE_ALEMBIC
       "Import geometry from .glb/.gltf (glTF), .fbx, .usd/.usda/.usdc/.usdz "
       "(USD), .abc (Alembic) or .obj (Wavefront) files. The parser dispatches "
       "on the file extension.\n\n"
       "Alembic: PolyMesh, SubD, and Points objects. Object dropdown picks "
       "which entry from a multi-mesh archive to load.\n\n"
#else
       "Import geometry from .glb/.gltf (glTF), .fbx, .usd/.usda/.usdc/.usdz "
       "(USD), or .obj (Wavefront) files. The parser dispatches on the file "
       "extension.\n\n"
       "Alembic (.abc) support is not built into this binary — rebuild with "
       "Alembic to enable it.\n\n"
#endif
       "glTF/FBX/USD: the Object dropdown lists \"All parts (merged)\" (the "
       "whole asset, each part's file transform baked in) plus one entry per "
       "part. USD phase 1 is static (mesh / hierarchy / UsdPreviewSurface "
       "color factors only). Animated glTF/FBX files play on the timeline: "
       "node transforms and "
       "skinned vertices are evaluated per frame (rigid transforms interpolate "
       "for motion blur). Freeze at Frame pins the evaluation to a fixed frame "
       "— the static-snapshot mode. The file's PBR material (base color, "
       "roughness, metallic, emission, transmission, IOR, diffuse texture) is "
       "applied to the node's Material and Texture Maps pages.\n\n"
       "File sequences: pick the series with the file picker's Sequence: mode "
       "(like the image Reader) — a one-file-per-frame series "
       "(liquid_#####.abc) plays on the timeline: "
       "the file numbered like each frame provides its content and topology may "
       "change per frame (Realflow mesh caches). Source frame numbers map "
       "natively (frame N = file N); Max Cached Frames bounds the mesh cache."
        "OBJ: positions, texture coords, and n-gon faces are honored. Group/"
        "object directives populate the Object dropdown when present; "
        "otherwise the file loads as a single mesh.\n\n"
        "Output Single Mesh (Object page): ON (default) — the classic single "
        "merged mesh above. OFF — object-hierarchy mode: every mesh part "
        "emits as its own 3D object (the glTF/FBX/USD/OBJ tree, filterable "
        "and [parentable]), and the Rebuild Materials button copies the file's "
        "materials into standalone Material3D nodes. glTF/FBX/USD/OBJ support "
        "both modes; Alembic currently keeps the single-mesh mode only."
    ).toStdString();
}

std::string
ReadGeo::getInputLabel(int inputNb) const
{
    if (inputNb == 0) return "Material";
    if (inputNb == 1) return "Image";
    return std::string();
}

// ---------------------------------------------------------------------------
// EffectInstance overrides: formats, bit depths
// ---------------------------------------------------------------------------

void
ReadGeo::addAcceptedComponents(int /*inputNb*/, std::list<ImagePlaneDesc>* comps)
{
    comps->push_back(ImagePlaneDesc::getRGBAComponents());
}

void
ReadGeo::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

bool
ReadGeo::isHostChannelSelectorSupported(bool*, bool*, bool*, bool*) const
{
    return false;
}

// ---------------------------------------------------------------------------
// Knobs
// ---------------------------------------------------------------------------

void
ReadGeo::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("File"));
    _imp->filePage = page;

    {
        KnobFilePtr fp = AppManager::createKnob<KnobFile>(this, tr("File"));
        fp->setName("filename");
        fp->setAsInputImage(); // file dialog: the Sequence:/File: combo groups one-file-per-frame geo caches
        fp->setFileExtensions(readGeoInputFileExtensions()); // only offer formats this node loads
        fp->setHintToolTip(tr("Path to a .glb/.gltf (glTF), .fbx, .usd/.usda/.usdc/.usdz (USD), .abc (Alembic) or .obj (Wavefront) geometry file.\n\n"
                              "In the file picker, Sequence: mode gathers a one-file-per-frame "
                              "series (e.g. liquid_00002.abc, liquid_00003.abc, ...) — the node "
                              "then plays it on the timeline: frame N evaluates the file numbered "
                              "N, frames outside the range hold at the sequence ends, gaps hold "
                              "the nearest earlier frame. Every frame is parsed independently, "
                              "so topology may change per frame (Realflow mesh caches and "
                              "friends). File: mode loads the picked file alone (static). "
                              "Frame-1-based re-timing or FPS mapping does not apply: source "
                              "frame numbers are native to the timeline."));
        fp->setAnimationEnabled(false);
        page->addKnob(fp);
        _imp->filePath = fp;
    }

    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Output Single Mesh"));
        k->setName("outputSingleMesh");
        k->setDefaultValue(true);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("ON (default): this node is the classic single-mesh import — one "
                             "merged or selected mesh on its output.\n\n"
                             "OFF: the file's full node hierarchy is exposed to the SceneGraph, "
                             "one entry per node/mesh with parent-child relationships preserved "
                             "(the archive/emitter behavior). glTF (.gltf/.glb), FBX, "
                             "USD (.usd/.usda/.usdc/.usdz), and OBJ files support the "
                             "hierarchy mode (OBJ: one entry per group, flat); .abc files "
                             "keep the single-mesh pipeline for now. Turning "
                             "the knob off reveals the archive "
                             "controls and hides the single-mesh ones (Object dropdown, Freeze "
                             "at Frame, Material/Texture pages)."));
        page->addKnob(k);
        _imp->outputSingleMesh = k;
    }

    {
        KnobChoicePtr obj = AppManager::createKnob<KnobChoice>(this, tr("Object"));
        obj->setName("objectPath");
        obj->setHintToolTip(tr("Select which geometry object to load. "
                               "\"All parts (merged)\" loads the whole asset with each "
                               "part's file transform baked in at the evaluated frame; "
                               "the individual entries load a single part."));
        page->addKnob(obj);
        _imp->objectPath = obj;
    }

    {
        KnobButtonPtr reload = AppManager::createKnob<KnobButton>(this, tr("Reload"));
        reload->setName("reload");
        reload->setHintToolTip(tr("Re-read the file and refresh the hierarchy."));
        // Keep Reload + the two USD import buttons together on one row.
        reload->setAddNewLine(false);
        page->addKnob(reload);
        _imp->reloadBtn = reload;
    }

    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Import Cameras"));
        k->setName("importCameras");
        k->setHintToolTip(tr("USD only: add one Camera3D per camera in the file "
                             "(rest transform + lens), then wire this ReadGeo and "
                             "the new cameras into a single Scene3D."));
        k->setAddNewLine(false);
        page->addKnob(k);
        _imp->importCamerasBtn = k;
    }

    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Import Lights"));
        k->setName("importLights");
        k->setHintToolTip(tr("USD only: add one Light3D per UsdLux light in the file "
                             "(rest transform, color, intensity, exposure), then "
                             "wire this ReadGeo and the new lights into a single "
                             "Scene3D."));
        page->addKnob(k);
        _imp->importLightsBtn = k;
    }

    // --- Object-hierarchy (multi-emit) controls — hidden while Output Single
    // Mesh is on (see applyModeVisibility) --- (Re-build Materials lives on the
    // Material page below, next to the material knobs it builds.)

    {
        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Object Filter"));
        k->setName("objectFilter");
        k->setDefaultValue(std::string());
        k->setHintToolTip(tr("Glob pattern matched against each entry's full path. "
                             "Use '*' for any substring. Empty = import everything."));
        page->addKnob(k);
        _imp->objectFilter = k;
    }

    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Include Meshes"));
        k->setName("includeMeshes");
        k->setDefaultValue(true);
        k->setHintToolTip(tr("If unchecked, mesh entries are skipped — useful for "
                             "locator/animation-only imports."));
        page->addKnob(k);
        _imp->includeMeshes = k;
    }

    {
        KnobBoolPtr rn = AppManager::createKnob<KnobBool>(this, tr("Reverse Normals"));
        rn->setName("reverseNormals");
        rn->setDefaultValue(false);
        rn->setHintToolTip(tr("Flip the face winding so normals point the other way. "
                              "Use the 3D viewport's Face Orientation shading mode to check: "
                              "blue = facing you, red = facing away."));
        page->addKnob(rn);
        _imp->reverseNormals = rn;
    }

    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Freeze at Frame"));
        k->setName("freezeAtFrame");
        k->setDefaultValue(false);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("Evaluate the file at a fixed frame instead of following the "
                             "timeline. Turns an animated glTF/FBX (or .abc) into a static "
                             "snapshot — the built mesh never changes with the playhead."));
        page->addKnob(k);
        _imp->freezeAtFrame = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Freeze Frame"));
        k->setName("freezeFrame");
        k->setDefaultValue(1);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("The frame the file is evaluated at while Freeze at Frame is on. "
                             "Changing it re-evaluates the snapshot immediately."));
        page->addKnob(k);
        _imp->freezeFrame = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Max Cached Frames"));
        k->setName("cacheFrames");
        k->setDefaultValue(72);
        k->setMinimum(1);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("How many sequence frames to keep built in memory (least-recently-"
                             "used eviction). Sequence meshes can be large, so the cap bounds "
                             "memory over long sequences; a scrub back re-parses evicted "
                             "frames. Only used while a file sequence is loaded."));
        page->addKnob(k);
        _imp->cacheFramesKnob = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Bake Transforms"));
        k->setName("bakeTransforms");
        k->setDefaultValue(true);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("Bake the part's file-authored transform into the vertices at "
                             "the evaluated frame. Only applies when a single part is picked "
                             "in the Object dropdown — merged mode always bakes. When off, "
                             "the part keeps its node-local vertices and the file's transform "
                             "animates through the node's transform slot (the user "
                             "Translate/Rotate/Scale composes on top of it). Default is on: "
                             "the ride path with a file's parent transform renders "
                             "misoriented in the viewport and empty in Cycles for the "
                             "standalone-part case the Re-build Materials set produces; "
                             "the baked path reproduces the archive look exactly."));
        page->addKnob(k);
        _imp->bakeTransforms = k;
    }

    // --- Object-hierarchy (multi-emit) controls, continued ---
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Show Bounding Box"));
        k->setName("showBBox");
        k->setDefaultValue(true);
        k->setHintToolTip(tr("Draw a dashed box in the 3D viewport enclosing all "
                             "mesh entries (their union at the current frame). "
                             "Uncheck to hide it."));
        page->addKnob(k);
        _imp->showBBox = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Frame Offset"));
        k->setName("frameOffset");
        k->setDefaultValue(0);
        k->setHintToolTip(tr("Offset the file's animation relative to the Natron timeline. "
                             "Object-hierarchy mode only."));
        page->addKnob(k);
        _imp->frameOffset = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("FPS"));
        k->setName("fps");
        k->setDefaultValue(0.0);
        k->setMinimum(0.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(120.0);
        k->setHintToolTip(tr("Frames per second used to map the file's animation "
                             "time onto the Natron timeline. 0 = use the project "
                             "frame rate. glTF/FBX animation time is continuous "
                             "seconds; this sets how many timeline frames span one "
                             "second of source animation. Object-hierarchy mode only."));
        page->addKnob(k);
        _imp->fpsKnob = k;
    }
    {
        // Foldable group (collapsed by default) so the path list does not eat
        // screen space; expands above the Archive Contents tree. Works for
        // both the checkbox-driven exclusions and manual path entry.
        KnobGroupPtr grp = AppManager::createKnob<KnobGroup>(this, tr("Excluded Paths"));
        grp->setName("excludedPathsGroup");
        grp->setDefaultValue(false); // collapsed by default
        grp->setHintToolTip(tr("Newline-separated entry paths to exclude from import. "
                               "Empty = nothing excluded."));
        page->addKnob(grp);

        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Excluded Paths"));
        k->setName("excludedPaths");
        k->setAsMultiLine();
        k->setDefaultValue(std::string());
        k->setSecret(false);
        grp->addKnob(k);
        _imp->excludedPaths = k;
    }

    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Use File Morph Weights"));
        k->setName("useFileMorphWeights");
        k->setDefaultValue(true);
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("When on, morph target (shape key) weights come from the "
                             "file's animation or rest values. When off, the per-target "
                             "Morph Weight knobs on this page drive every target instead "
                             "— keyframable, so you can animate your own blends. The "
                             "knobs appear after a file with morph targets is loaded."));
        page->addKnob(k);
        _imp->useFileMorphWeights = k;
    }
    {
        // Serialization container for the morph-weight knobs: one line per
        // target, "<setId>|<targetIdx>|<label>" (see geoArchiveEncodeMorphList).
        // Hidden from the GUI; the knob list itself is rebuilt from it on
        // project load (onKnobsAboutToBeLoaded) so values + keyframes restore.
        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Morph Target List"));
        k->setName("morphNames");
        k->setAsMultiLine();
        k->setDefaultValue(std::string());
        k->setSecret(true);
        k->setAnimationEnabled(false);
        page->addKnob(k);
        _imp->morphNames = k;
    }

    {
        // Same compact read-only style as ReadGeoArchive: single-line LABEL
        // mode renders the value as plain text in the row's label column.
        KnobStringPtr infoKnob = AppManager::createKnob<KnobString>(this, tr("Info"));
        infoKnob->setName("info");
        infoKnob->setAsLabel();
        infoKnob->setAnimationEnabled(false);
        infoKnob->setEvaluateOnChange(false);
        infoKnob->setIsPersistent(false);
        infoKnob->setDefaultValue("Set file path to a .glb/.gltf, .fbx, .usd/.usda/.usdc/.usdz, .abc or .obj file.");
        page->addKnob(infoKnob);
        _imp->info = infoKnob;
    }

    // Transform page
    KnobPagePtr xformPage = AppManager::createKnob<KnobPage>(this, tr("Transform"));
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Translate X"));
        k->setName("translateX"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-100.0); k->setDisplayMaximum(100.0);
        xformPage->addKnob(k); _imp->translateX = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Translate Y"));
        k->setName("translateY"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-100.0); k->setDisplayMaximum(100.0);
        xformPage->addKnob(k); _imp->translateY = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Translate Z"));
        k->setName("translateZ"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-100.0); k->setDisplayMaximum(100.0);
        xformPage->addKnob(k); _imp->translateZ = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Rotate X"));
        k->setName("rotateX"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-180.0); k->setDisplayMaximum(180.0);
        xformPage->addKnob(k); _imp->rotateX = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Rotate Y"));
        k->setName("rotateY"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-180.0); k->setDisplayMaximum(180.0);
        xformPage->addKnob(k); _imp->rotateY = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Rotate Z"));
        k->setName("rotateZ"); k->setDefaultValue(0.0); k->setAnimationEnabled(true);
        k->setDisplayMinimum(-180.0); k->setDisplayMaximum(180.0);
        xformPage->addKnob(k); _imp->rotateZ = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Scale X"));
        k->setName("scaleX"); k->setDefaultValue(1.0); k->setAnimationEnabled(true);
        k->setMinimum(0.01); k->setDisplayMinimum(0.1); k->setDisplayMaximum(10.0);
        xformPage->addKnob(k); _imp->scaleX = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Scale Y"));
        k->setName("scaleY"); k->setDefaultValue(1.0); k->setAnimationEnabled(true);
        k->setMinimum(0.01); k->setDisplayMinimum(0.1); k->setDisplayMaximum(10.0);
        xformPage->addKnob(k); _imp->scaleY = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Scale Z"));
        k->setName("scaleZ"); k->setDefaultValue(1.0); k->setAnimationEnabled(true);
        k->setMinimum(0.01); k->setDisplayMinimum(0.1); k->setDisplayMaximum(10.0);
        xformPage->addKnob(k); _imp->scaleZ = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Uniform Scale"));
        k->setName("uniformScale"); k->setDefaultValue(1.0); k->setAnimationEnabled(true);
        k->setMinimum(0.0001);
        k->setDisplayMinimum(0.001); k->setDisplayMaximum(10.0);
        k->setHintToolTip(tr("Multiplies Scale X/Y/Z, so the whole object resizes from one "
                             "knob. The display range goes below 0.01 on purpose: imported "
                             "assets are often authored in centimetres or millimetres, and "
                             "0.01 (cm to m) or 0.001 (mm to m) is the usual correction."));
        xformPage->addKnob(k); _imp->uniformScale = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Rotation Pivot"));
        k->setName("rotationPivot");
        std::vector<ChoiceOption> opts;
        opts.push_back(ChoiceOption("Bounding-Box Center", "", ""));
        opts.push_back(ChoiceOption("Authored Origin", "", ""));
        opts.push_back(ChoiceOption("World Origin", "", ""));
        k->populateChoices(opts);
        k->setDefaultValue(0);  // Bounding-Box Center
        k->setHintToolTip(tr("Point the Translate/Rotate/Scale knobs pivot around. "
                             "Bounding-Box Center encloses the node's content at its "
                             "centre — the same pivot every mode uses."));
        xformPage->addKnob(k);
        _imp->rotationPivot = k;
    }

    // Material page
    createSubdivisionKnobs(this, page, _imp->subdKnobs);
    createCryptomatteKnobs(this);

    KnobPagePtr matPage = AppManager::createKnob<KnobPage>(this, tr("Material"));
    {
        // Re-build Materials (multi-emit only): per material-bearing part, one
        // ReadGeo scoped to that part via its Object dropdown and a Material3D
        // wired into the ReadGeo's Material input (diffuse map / PBR values
        // carried over from the file), all assembled under a Group3D. The
        // rebuilt set replicates this node's hierarchy output 100% — nothing
        // connects back to it. Lives on the Material tab, next to the material
        // knobs it builds.
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Re-build Materials"));
        k->setName("rebuildMaterials");
        k->setAnimationEnabled(false);
        k->setHintToolTip(tr("Analyze the imported object's structure and build a standalone "
                             "material composition in the node editor beside this node: "
                             "per material-bearing part, one ReadGeo scoped to that part via "
                             "its Object dropdown and a Material3D wired into the ReadGeo's "
                             "Material input (diffuse map / PBR values carried over from the "
                             "file), all assembled under a Group3D. The rebuilt set "
                             "replicates this node's hierarchy output 100% — nothing "
                             "connects back to it."));
        matPage->addKnob(k);
        _imp->rebuildMaterialsBtn = k;
    }
    {
        KnobColorPtr k = AppManager::createKnob<KnobColor>(this, tr("Base Color"), 3);
        k->setName("baseColor");
        k->setDefaultValue(0.8, 0); k->setDefaultValue(0.8, 1); k->setDefaultValue(0.8, 2);
        k->setAnimationEnabled(true);
        matPage->addKnob(k); _imp->baseColor = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Roughness"));
        k->setName("roughness"); k->setDefaultValue(0.5);
        k->setMinimum(0.0); k->setMaximum(1.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        matPage->addKnob(k); _imp->roughness = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Metallic"));
        k->setName("metallic"); k->setDefaultValue(0.0);
        k->setMinimum(0.0); k->setMaximum(1.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        matPage->addKnob(k); _imp->metallic = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Specular"));
        k->setName("specular"); k->setDefaultValue(0.5);
        k->setMinimum(0.0); k->setMaximum(1.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        matPage->addKnob(k); _imp->specular = k;
    }
    {
        KnobColorPtr k = AppManager::createKnob<KnobColor>(this, tr("Emission Color"), 3);
        k->setName("emissionColor");
        k->setDefaultValue(1.0, 0); k->setDefaultValue(1.0, 1); k->setDefaultValue(1.0, 2);
        matPage->addKnob(k); _imp->emissionColor = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Emission Strength"));
        k->setName("emissionStrength"); k->setDefaultValue(0.0);
        k->setMinimum(0.0); k->setDisplayMinimum(0.0); k->setDisplayMaximum(10.0);
        matPage->addKnob(k); _imp->emissionStrength = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Transmission"));
        k->setName("transmission"); k->setDefaultValue(0.0);
        k->setMinimum(0.0); k->setMaximum(1.0);
        k->setDisplayMinimum(0.0); k->setDisplayMaximum(1.0);
        k->setHintToolTip(tr("0 = opaque, 1 = fully transparent (glass). Use with IOR."));
        matPage->addKnob(k); _imp->transmission = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("IOR"));
        k->setName("ior"); k->setDefaultValue(1.45);
        k->setMinimum(1.0); k->setDisplayMinimum(1.0); k->setDisplayMaximum(2.5);
        k->setHintToolTip(tr("Index of refraction. Glass=1.5, Water=1.33, Diamond=2.42"));
        matPage->addKnob(k); _imp->ior = k;
    }
    // Texture Maps page — order: Diffuse, Metallic, Roughness, Emission, Normal
    KnobPagePtr texPage = AppManager::createKnob<KnobPage>(this, tr("Texture Maps"));
    {
        KnobFilePtr k = AppManager::createKnob<KnobFile>(this, tr("Diffuse Map"));
        k->setName("textureFile");
        k->setHintToolTip(tr("Base color / albedo texture. Supports .exr, .hdr, .png, .jpg"));
        texPage->addKnob(k); _imp->textureFile = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Diffuse Colorspace"));
        k->setName("diffuseColorspace");
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("sRGB", "", "sRGB gamma-encoded (PNG, JPEG)"));
        entries.push_back(ChoiceOption("Linear", "", "Linear / scene-referred (EXR, HDR)"));
        entries.push_back(ChoiceOption("ACEScg", "", "ACEScg (AP1 linear, ACES pipeline)"));
        entries.push_back(ChoiceOption("Raw", "", "Raw data, no conversion"));
        k->populateChoices(entries);
        k->setDefaultValue(0);
        k->setHintToolTip(tr("Color space of the diffuse texture file."));
        texPage->addKnob(k); _imp->diffuseColorspace = k;
    }

    // --- Display page: viewport-only controls for the archive's locator
    // gizmos (multi-emit mode; Viewport3D::drawTransformNode reads by name).
    // Ported from ReadGeoArchive::initializeKnobs.
    KnobPagePtr dispPage = AppManager::createKnob<KnobPage>(this, tr("Display"));
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Show Locators"));
        k->setName("showLocators");
        k->setDefaultValue(true);
        k->setAnimationEnabled(false);
        k->setEvaluateOnChange(false);
        k->setHintToolTip(tr("Draw a small locator at each transform node in the 3D "
                             "viewport. Turn off to declutter archives with many "
                             "transform nodes."));
        dispPage->addKnob(k);
        _imp->showLocators = k;
    }
    {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr("Locator Size"));
        k->setName("locatorSize");
        k->setDefaultValue(0.8);
        k->setMinimum(0.0);
        k->setDisplayMinimum(0.0);
        k->setDisplayMaximum(5.0);
        k->setAnimationEnabled(false);
        k->setEvaluateOnChange(false);
        k->setHintToolTip(tr("World-space size of the locator gizmos in the 3D viewport."));
        dispPage->addKnob(k);
        _imp->locatorSize = k;
    }

    // Initial per-mode knob visibility follows the default knob value
    // (single mesh ON).
    applyModeVisibility();
}

bool
ReadGeo::knobChanged(KnobI* k, ValueChangedReasonEnum reason,
                     ViewSpec /*view*/, double /*time*/, bool /*originatedFromMainThread*/)
{
    // Re-entrancy guard: loadAlembicGeo modifies knobs which would trigger knobChanged again
    if (_imp->isLoading) {
        return false;
    }

    // --- Output Single Mesh: the universal node's mode switch -------------
    // Flip the knob visibility, drop BOTH modes' caches (a doorway from one
    // mode must never serve the other's data) and re-load the current file
    // under the new semantics.
    if (_imp->outputSingleMesh.lock().get() == k) {
        applyModeVisibility();
        {
            std::lock_guard<std::mutex> lk(_meshMutex);
            _lastMeshData.reset();
            _imp->sceneLoaded = false;
            _imp->builtCache.clear();
            _imp->frameCache.clear();
            _imp->seq = GeoSequenceInfo();
            _imp->visible.clear();
            _imp->entryMaterials.clear();
            _imp->meshMaterials.clear();
            _imp->mergedMaterialList.clear();
            _imp->mergedMaterialAdapters.clear();
            _imp->seqRt.clear();
            _imp->rt.clear();
            _imp->abcEntries.clear();
            _imp->abcVisible.clear();
            _imp->abcSeqRt.clear();
            _imp->abcLoaded = false;
        }
        KnobFilePtr fp = _imp->filePath.lock();
        loadGeoFromFile(fp ? fp->getValue() : std::string());
        return true;
    }

    // --- Object-hierarchy (multi-emit) knobs -------------------------------
    // Filter knobs re-run the archive loader (cheap relative to a file read;
    // keeps applied state == knob state — ReadGeoArchive's isFilter pattern).
    const bool isMultiFilter =
        _imp->objectFilter.lock().get() == k ||
        _imp->includeMeshes.lock().get() == k ||
        _imp->excludedPaths.lock().get() == k;
    if (isMultiFilter) {
        KnobFilePtr fp = _imp->filePath.lock();
        loadGeoFromFile(fp ? fp->getValue() : std::string());
        return true;
    }
    // Re-build Materials (multi-emit only).
    if (_imp->rebuildMaterialsBtn.lock().get() == k) {
        if (isMultiEmit()) {
            rebuildMaterialsSet();
        }
        return true;
    }
    // Frame Offset / FPS: re-map the animation timing — the frame cache keys
    // shift meaning, so drop the caches (no re-parse needed).
    if (_imp->frameOffset.lock().get() == k || _imp->fpsKnob.lock().get() == k) {
        {
            std::lock_guard<std::mutex> lk(_meshMutex);
            _imp->builtCache.clear();
            _imp->frameCache.clear();
            _imp->rt.clearFrameCache();
            _imp->seqRt.clear();
        }
        return true;
    }

    // USD cameras / lights import (spawns Camera3D / Light3D + a Scene3D).
    if (_imp->importCamerasBtn.lock().get() == k) {
        importUsdSceneObjects(true);
        return true;
    }
    if (_imp->importLightsBtn.lock().get() == k) {
        importUsdSceneObjects(false);
        return true;
    }

    if (_imp->filePath.lock().get() == k || _imp->reloadBtn.lock().get() == k) {
        // The File knob is setAsInputImage, so KnobFile::evaluateValueChangeOnTimeChange()
        // pushes an UNCHANGED value with the TimeChanged reason on every timeline
        // tick while the settings panel is open. Re-running loadGeoFromFile for it
        // cleared the per-frame caches and re-parsed the file on every scrub step
        // (the scrub slowdown). A timeline tick is not a source change; a real
        // path edit, Object change or Re-import still reloads.
        if (_imp->filePath.lock().get() == k &&
            reason == eValueChangedReasonTimeChanged) {
            return true;
        }
        loadGeoFromFile(_imp->filePath.lock()->getValue());
        return true;
    }

    // Object dropdown changed: reload the selected object from the already-open file
    if (_imp->objectPath.lock().get() == k) {
        loadGeoFromFile(_imp->filePath.lock()->getValue());
        return true;
    }

    // Reverse Normals: re-run the loader so the flip is applied to freshly
    // built data (keeps applied state == knob state, no toggle bookkeeping).
    if (_imp->reverseNormals.lock().get() == k) {
        loadGeoFromFile(_imp->filePath.lock()->getValue());
        return true;
    }

    // Freeze at Frame / Freeze Frame: the built-mesh cache is keyed by the
    // source frame key, so a freeze change remaps what a key evaluates to —
    // drop the built meshes. Freezing also toggles frame-varying metadata
    // (a frozen file is static), so refresh it.
    if (_imp->freezeAtFrame.lock().get() == k || _imp->freezeFrame.lock().get() == k) {
        {
            std::lock_guard<std::mutex> lk(_meshMutex);
            _imp->builtCache.clear();
        }
        refreshMetadata_public(true);
        return true;
    }

    // Max Cached Frames: re-caps the sequence frame LRUs (the single-mode
    // mesh cache and the multi-mode per-frame runtime cache).
    if (_imp->cacheFramesKnob.get() == k) {
        _imp->frameCache.setCapacity(_imp->cacheFramesKnob->getValue());
        _imp->seqRt.setCapacity(_imp->cacheFramesKnob->getValue());
        return true;
    }

    // Bake Transforms: only re-keys the single-part build (no timing change),
    // so drop the built meshes but leave the metadata alone. In multi-emit
    // mode the flag IS the firing mechanism (ReadGeoArchive semantics):
    // flip the runtime flag and drop its frame evaluations + the per-frame
    // pre-baked runtimes (they bake at parse time).
    if (_imp->bakeTransforms.lock().get() == k) {
        {
            std::lock_guard<std::mutex> lk(_meshMutex);
            _imp->builtCache.clear();
            _imp->frameCache.clear();
            if (isMultiEmit()) {
                // Multi-emit places every entry by its own world matrix
                // (ArchiveProvider/SceneGraph), so baking world into the
                // payload too would apply the transform twice — parts with a
                // non-identity local transform (shoes, buttons, garments)
                // fly off while the near-origin body looks fine. Keep payloads
                // in file-local space; the node transform carries the world.
                _imp->rt.bakeMeshWorld = false;
                _imp->rt.clearFrameCache();
                _imp->seqRt.clear();
            }
        }
        return true;
    }

    // Morph-weight edits (Use File Morph Weights off): the runtime's frame
    // cache and the built-mesh cache both embed the weights, so drop both —
    // same pattern as the Bake Transforms branch (ReadGeoArchive mirrors it).
    bool isMorphKnob = (_imp->useFileMorphWeights.lock().get() == k);
    if (!isMorphKnob) {
        for (std::size_t i = 0; i < _imp->morphWeightKnobs.size() && !isMorphKnob; ++i) {
            isMorphKnob = (_imp->morphWeightKnobs[i].lock().get() == k);
        }
    }
    if (isMorphKnob) {
        {
            std::lock_guard<std::mutex> lk(_meshMutex);
            KnobBoolPtr uf = _imp->useFileMorphWeights.lock();
            _imp->rt.morphOverrideEnabled = uf ? !uf->getValue() : false;
            if (!_imp->rt.morphOverrideEnabled) {
                _imp->rt.morphOverrideWeights.clear();
            }
            _imp->rt.clearFrameCache();
            _imp->builtCache.clear();
        }
        // The toggle changes frame-varying semantics (animated user weights);
        // a plain weight edit does not.
        if (_imp->useFileMorphWeights.lock().get() == k) {
            refreshMetadata_public(true);
        }
        return true;
    }

    return false;
}

void
ReadGeo::loadGeoFromFile(const std::string& path)
{
    // Serialise (re)loads against getMeshData readers on render threads.
    std::unique_lock<std::mutex> lk(_meshMutex);

    const bool dbgLoad = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    const std::chrono::steady_clock::time_point tLoadStart =
        std::chrono::steady_clock::now();
    auto loadStamp = [dbgLoad, tLoadStart](const char* what) {
        if (!dbgLoad) return;
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tLoadStart;
        std::fprintf(stderr, "[GEOIO] load %-16s %.3fs\n", what, d.count());
    };

    // GUI-only progress bridge: heavy scene builds start a ProgressPanel task
    // inside loadSceneGeo; this callback pumps the GUI safely by releasing the
    // load lock during processEvents (a re-entrant viewport/getMeshData call
    // must never try to lock the non-recursive _meshMutex on this thread).
    std::function<bool(double)> progressFn;
    {
        AppInstancePtr progressApp = getApp();
        NodePtr progressNode = getNode();
        if (progressApp && progressNode && !progressApp->isBackground()) {
            progressFn = [&lk, progressApp, progressNode](double t) -> bool {
                if (!lk.owns_lock()) {
                    return true;
                }
                lk.unlock();
                const bool ok = progressApp->progressUpdate(progressNode, t);
                lk.lock();
                return ok;
            };
        }
    }

    // Drop the previous geometry FIRST — clearing the path or a failed load
    // must not keep serving the old mesh (stale-render class).
    _lastMeshData.reset();

    // Any non-scene load below clears the scene-format state; a scene load
    // re-populates it (loadSceneGeo). Clearing also covers the built-mesh
    // cache (keyed by frame/selection/bake — meaningless across files) and
    // the sequence frame cache + detection state. The multi-emit (archive)
    // state is cleared the same way so a mode or extension switch never
    // serves stale entries.
    _imp->sceneLoaded = false;
    _imp->builtCache.clear();
    _imp->seq = GeoSequenceInfo();
    _imp->frameCache.clear();
    _imp->visible.clear();
    _imp->entryMaterials.clear();
    _imp->meshMaterials.clear();
    _imp->mergedMaterialList.clear();
    _imp->mergedMaterialAdapters.clear();
    _imp->seqRt.clear();
    _imp->rt.clear();
    _imp->abcEntries.clear();
    _imp->abcVisible.clear();
    _imp->abcSeqRt.clear();
    _imp->abcLoaded = false;

    if (path.empty()) {
        _lastDisplayMesh.reset();
        // No file �?" no morph targets either; drop any weight knobs from a
        // previously loaded file.
        std::vector<GeoMorphTargetRef> none;
        if (syncMorphWeightKnobs(none)) {
            recreateKnobs(true);
        }
        if (KnobStringPtr infoK = _imp->info.lock()) {
            infoK->setValue(std::string("No file selected."));
        }
        refreshMetadata_public(true);
        return;
    }

    // Helper: lowercase extension of `path` ("foo.OBJ" â†’ ".obj").
    auto extOf = [](const std::string& p) -> std::string {
        const size_t dot = p.find_last_of('.');
        if (dot == std::string::npos) return std::string();
        std::string e = p.substr(dot);
        std::transform(e.begin(), e.end(), e.begin(),
                       [](unsigned char c){ return (char)std::tolower(c); });
        return e;
    };

    // Re-entrancy guard: loading modifies knobs which would re-trigger knobChanged.
    _imp->isLoading = true;

    // Stale-material guard (below): did this call REPLACE a previously loaded
    // DIFFERENT file? loadPath (not `path`) — sequences resolve to frame 0.

    // Detect the sequence from the stored value BEFORE loading. With the
    // Read-node dialog practice the value is either a '#' pattern (the
    // dialog's Sequence: mode) or a literal path (File: mode); detection
    // falls back to static single-file semantics when the pattern matches
    // nothing.
    std::string loadPath = path;
    _imp->seq = detectGeoSequence(path);
    if (_imp->seq.isSequence) {
        // The stored value is a '#' pattern — the per-frame files are the
        // sequence's frames: load the first frame file as the REFERENCE (its
        // dropdown, materials and rest metadata all come from it), while
        // getMeshData evaluates the sequence's per-frame files.
        std::map<int, std::string>::const_iterator f0 = _imp->seq.files.begin();
        if (f0 != _imp->seq.files.end()) {
            loadPath = f0->second;
        } else {
            _imp->seq = GeoSequenceInfo();
        }
    }

    const std::string e = extOf(loadPath);
    // Stale-material guard: did this call REPLACE a previously loaded
    // DIFFERENT file? loadPath (not `path`) — sequences resolve to frame 0.
    const std::string prevLoaded = _imp->loadedFilePath;
    const bool fileChanged = prevLoaded.empty() ? false : (prevLoaded != loadPath);
    if (fileChanged) {
        _lastDisplayMesh.reset();
    }
    const bool multiEmit = isMultiEmit();
    if (multiEmit) {
        // Object-hierarchy mode: the formats the GeoArchiveRuntime parse
        // covers (glTF/FBX + static USD) plus OBJ groups (phase 2). Alembic
        // hierarchy support lands in phase 3 — keep the message explicit.
        if (e == ".gltf" || e == ".glb" || e == ".fbx" ||
            e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz") {
            loadArchiveGeo(path, progressFn ? &progressFn : nullptr);
        } else if (e == ".obj") {
            loadObjArchiveGeo(path);
        } else if (e == ".abc") {
            loadAbcArchiveGeo(path);
        }
    } else if (e == ".obj") {
        loadObjGeo(loadPath);
    } else if (e == ".abc") {
#ifdef NATRON_HAVE_ALEMBIC
        loadAlembicGeo(loadPath);
#else
        setPersistentMessage(eMessageTypeError,
            "Alembic support not built into this Natron binary. "
            "Use a .obj file, or rebuild Natron with Alembic.");
#endif
    } else if (e == ".gltf" || e == ".glb" || e == ".fbx" ||
               e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz") {
        loadSceneGeo(loadPath, progressFn ? &progressFn : nullptr);
    } else {
        setPersistentMessage(eMessageTypeError,
            "Unsupported file extension. Use .glb/.gltf, .fbx, .usd/.usda/.usdc/.usdz, "
            ".abc (Alembic) or .obj (Wavefront).");
    }

    loadStamp("dispatch");
    // Non-scene formats carry no morph targets: drop any weight knobs left
    // over from a previous scene-format file (the runtime is not touched
    // here — loadSceneGeo manages it for the scene formats).
    if (!(e == ".gltf" || e == ".glb" || e == ".fbx" ||
          e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz")) {
        std::vector<GeoMorphTargetRef> none;
        if (syncMorphWeightKnobs(none)) {
            recreateKnobs(true);
        }
    }

    // Sequence loaded: annotate the info line the loader just wrote. The
    // archive (multi-emit) loader composes its own info line, including seq.
    if (!multiEmit && _imp->seq.isSequence) {
        KnobStringPtr infoK = _imp->info.lock();
        if (infoK) {
            std::ostringstream seqInfo;
            seqInfo << infoK->getValue()
                    << " | seq frames ";
            {
                // Effective timeline range (renumbered evaluation — first
                // file at frame 1; frameOffset shifts it).
                KnobIntPtr fo = _imp->frameOffset.lock();
                int ef0 = 1, ef1 = 1;
                _imp->seq.evalRange(fo ? fo->getValue() : 0, ef0, ef1);
                seqInfo << ef0 << "-" << ef1;
            }
            seqInfo << " (" << _imp->seq.files.size() << " files)";
            infoK->setValue(seqInfo.str());
        }
    }

    // File swap on the OBJ/ABC single loaders: they never touch the material
    // knobs (obj/abc carry no file materials) — a swapped file must not
    // inherit the previous file's material/texture (scène formats reset in
    // loadSceneGeo). Same file (Reload / filter re-run) keeps user settings.
    if (!multiEmit && fileChanged && e != ".gltf" && e != ".glb" && e != ".fbx" &&
        e != ".usd" && e != ".usda" && e != ".usdc" && e != ".usdz") {
        resetMaterialKnobs();
    }

    _imp->isLoading = false;
    loadStamp("pre-metadata");
    // Re-read metadata so getPreferredMetadata picks up the new
    // hasAnimatedXform / hasAnimatedVerts flags (Scene3D + ScanlineRender
    // cache need to see frame-varying when the new file has animation).
    refreshMetadata_public(true);
    loadStamp("metadata");

    // Auto-refresh the consumer widgets (Archive contents tree). Outside
    // _meshMutex - the slot calls getEntryTree which takes it (the
    // ReadAlembicArchive deadlock lesson).
    lk.unlock();
    Q_EMIT archiveReloaded();
    // The loader may finish before any consumer repaint is scheduled (scripted
    // graph creation, project open, or a Cycles viewer that rendered while the
    // archive was still parsing). Refresh every viewer once the mesh cache is
    // publishable, outside _meshMutex.
    if (getApp()) getApp()->redrawAllViewers();
    loadStamp("emit");
}

void
ReadGeo::onKnobsLoaded()
{
    // A project saved with the knob toggled does not fire knobChanged on the
    // restore — re-derive the per-mode knob visibility from the restored
    // value before the load path runs.
    applyModeVisibility();
    // After a project load the file-path knob is restored, but no knobChanged
    // fires for it, so the geometry is never read into memory — the user used to
    // have to hit "Reload" manually. Load it here so the saved scene appears
    // immediately. (loadGeoFromFile is a no-op for an empty path.)
    KnobFilePtr fileKnob = _imp->filePath.lock();
    if (fileKnob) {
        loadGeoFromFile( fileKnob->getValue() );
    }
}

// ---------------------------------------------------------------------------
// Alembic loading
// ---------------------------------------------------------------------------

void
ReadGeo::loadAlembicGeo(const std::string& path)
{
#ifdef NATRON_HAVE_ALEMBIC
    using namespace Alembic::AbcGeom;

    // Crash bisect tracer (liquid.abc 0xC0000005 during load): every stage
    // prints + flushes so a dead process leaves the last stage behind.
    const bool dbgAbc = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    struct AbcTrace {
        explicit AbcTrace(bool on) : on(on) {}
        ~AbcTrace() { if (on) { std::fprintf(stderr, "[RG-ABC2] load end\n"); std::fflush(stderr); } }
        void step(const char* s) const
        {
            if (!on) return;
            std::fprintf(stderr, "[RG-ABC2] %s\n", s);
            std::fflush(stderr);
        }
        bool on;
    } trace(dbgAbc);
    trace.step("enter");

    try {
        // Verify file is readable before handing to Alembic
        {
            FILE* testF = fopen(path.c_str(), "rb");
            if (!testF) {
                setPersistentMessage(eMessageTypeError, "Cannot open file: " + path);
                return;
            }
            fclose(testF);
        }
        trace.step("file readable");

        // Open archive with Ogawa reader
        Alembic::AbcCoreOgawa::ReadArchive reader;
        IArchive archive(reader, path);
        IObject top = archive.getTop();
        trace.step("archive open");

        // --- Discover geometry objects ---
        // Start from top's children (not top itself) so paths don't include
        // the root "ABC" name. navigateToObject starts FROM top, so paths
        // must be relative to top's children.
        _imp->geoPaths.clear();
        for (size_t i = 0; i < top.getNumChildren(); ++i) {
            findGeoRecursive(top.getChild(i), "", _imp->geoPaths);
        }

        if (_imp->geoPaths.empty()) {
            setPersistentMessage(eMessageTypeError, "No geometry found in " + path);
            return;
        }

        // --- Populate the Object dropdown ---
        KnobChoicePtr objKnob = _imp->objectPath.lock();
        if (objKnob) {
            std::vector<ChoiceOption> entries;
            for (const std::string& gp : _imp->geoPaths) {
                entries.push_back(ChoiceOption(gp, "", ""));
            }
            objKnob->populateChoices(entries);
            // Keep current selection if still valid, otherwise default to 0
            int curIdx = objKnob->getValue();
            if (curIdx < 0 || curIdx >= (int)_imp->geoPaths.size()) {
                objKnob->setDefaultValue(0);
            }
        }

        // --- Determine which object is selected ---
        int selectedIdx = 0;
        if (objKnob) {
            selectedIdx = objKnob->getValue();
            if (selectedIdx < 0 || selectedIdx >= (int)_imp->geoPaths.size()) {
                selectedIdx = 0;
            }
        }
        std::string selectedPath = _imp->geoPaths[selectedIdx];
        trace.step("object selected");

        // --- Navigate to the selected object ---
        IObject obj;
        if (!navigateToObject(top, selectedPath, obj)) {
            setPersistentMessage(eMessageTypeError, "Object not found: " + selectedPath);
            return;
        }

        // --- Allocate MeshData FIRST, before touching any Alembic sample data ---
        MeshDataPtr mesh = std::make_shared<MeshData>();

        // Reset animation caches in case the user is reloading a different file.
        _imp->hasAnimatedVerts = false;
        _imp->numVertexSamples = 0;
        _imp->vertexSamples.clear();
        _imp->abcVaryingTopology = false;
        _imp->abcVaryingSamples.clear();

        bool isPoly = IPolyMesh::matches(obj.getHeader());
        bool isSubD = ISubD::matches(obj.getHeader());

        if (isPoly) {
            IPolyMesh polyMesh(obj);
            IPolyMeshSchema schema = polyMesh.getSchema();
            IPolyMeshSchema::Sample sample;
            schema.get(sample);

            // Raw pointer access -- avoids Imath::V3f struct layout dependency
            const void* posPtr     = sample.getPositions()->get();
            size_t      numVerts   = sample.getPositions()->size();
            const void* idxPtr     = sample.getFaceIndices()->get();
            size_t      numIdx     = sample.getFaceIndices()->size();
            const void* cntPtr     = sample.getFaceCounts()->get();
            size_t      numFaces   = sample.getFaceCounts()->size();

            readMeshArrays(posPtr, numVerts, idxPtr, numIdx, cntPtr, numFaces, mesh.get());
            trace.step("sample0 read");

            // Pre-load all vertex samples if the mesh is animated. Topology
            // (faceIndices/faceCounts) is assumed constant — only positions
            // change. Stored in _imp->vertexSamples for per-frame memcpy via
            // updateVerticesAtTime. See ReadGeoPrivate::hasAnimatedVerts.
            // EXCEPTION: exporters like RealFlow's stitched Alembic GROW the
            // POSITION array every sample (particles being born) — those
            // samples don't match sample 0's size and the lerp arrays above
            // stay empty, so the mesh froze on sample 0 while scrubbing.
            // Detect that and pre-load one FULL MeshData per sample instead
            // (served by nearest-sample lookup from getMeshData).
            const size_t numVertSamples = schema.getNumSamples();
            if (dbgAbc) {
                std::fprintf(stderr, "[RG-ABC2] numVertSamples=%u numVerts=%u numFaces=%u\n",
                             (unsigned)numVertSamples, (unsigned)numVerts, (unsigned)numFaces);
                std::fflush(stderr);
            }
            bool topologyConstant = true;
            std::vector<size_t> sampleVertCounts;
            if (numVertSamples > 1) {
                sampleVertCounts.reserve(numVertSamples);
                for (size_t s = 0; s < numVertSamples; ++s) {
                    Alembic::Abc::ISampleSelector ss((Alembic::Abc::index_t)s);
                    IPolyMeshSchema::Sample peek;
                    schema.get(peek, ss);
                    const Alembic::Abc::P3fArraySamplePtr& p = peek.getPositions();
                    const size_t c = p ? p->size() : 0;
                    sampleVertCounts.push_back(c);
                    if (c != numVerts) topologyConstant = false;
                    if (dbgAbc && (s % 10 == 0 || s + 1 == numVertSamples)) {
                        std::fprintf(stderr, "[RG-ABC2] peek s=%u c=%u\n",
                                     (unsigned)s, (unsigned)c);
                        std::fflush(stderr);
                    }
                }
            }
            if (numVertSamples > 1 && !topologyConstant) {
                // Varying topology: full per-sample MeshData pre-load.
                _imp->hasAnimatedVerts = true;
                _imp->abcVaryingTopology = true;
                _imp->numVertexSamples = numVertSamples;
                _imp->vertexSamples.clear();
                _imp->abcVaryingSamples.assign(numVertSamples, MeshDataPtr());
                for (size_t s = 0; s < numVertSamples; ++s) {
                    Alembic::Abc::ISampleSelector ss((Alembic::Abc::index_t)s);
                    IPolyMeshSchema::Sample animSample;
                    schema.get(animSample, ss);
                    const Alembic::Abc::P3fArraySamplePtr& positions = animSample.getPositions();
                    if (!positions || positions->size() == 0) continue;
                    MeshDataPtr vary(new MeshData);
                    const void* aPos = reinterpret_cast<const void*>(positions->get());
                    const size_t aNumVerts = positions->size();
                    const void* aIdx = animSample.getFaceIndices() ?
                                           animSample.getFaceIndices()->get() : nullptr;
                    const size_t aNumIdx = animSample.getFaceIndices() ?
                                           animSample.getFaceIndices()->size() : 0;
                    const void* aCnt = animSample.getFaceCounts() ?
                                           animSample.getFaceCounts()->get() : nullptr;
                    const size_t aNumFaces = animSample.getFaceCounts() ?
                                             animSample.getFaceCounts()->size() : 0;
                    if (aIdx && aCnt) {
                        readMeshArrays(aPos, aNumVerts, aIdx, aNumIdx, aCnt, aNumFaces,
                                       vary.get());
                        importBuildEdgeIndices(vary.get());
                        if (dbgAbc && (s % 10 == 0 || s + 1 == numVertSamples)) {
                            std::fprintf(stderr, "[RG-ABC2] varying preload s=%u verts=%u\n",
                                         (unsigned)s, (unsigned)aNumVerts);
                            std::fflush(stderr);
                        }
                        IV2fGeomParam uvParamA = schema.getUVsParam();
                        if (uvParamA.valid()) {
                            // Guarded manual expansion — see
                            // readAlembicUvParamSel; getExpanded reads OOB on
                            // malformed per-sample UV indices.
                            readAlembicUvParamSel(uvParamA, ss, vary.get());
                        }
                        _imp->abcVaryingSamples[s] = vary;
                    }
                }
            } else if (numVertSamples > 1) {
                _imp->hasAnimatedVerts = true;
                _imp->numVertexSamples = numVertSamples;
                _imp->vertexSamples.assign(numVertSamples, std::vector<float>());
                for (size_t s = 0; s < numVertSamples; ++s) {
                    Alembic::Abc::ISampleSelector ss((Alembic::Abc::index_t)s);
                    IPolyMeshSchema::Sample animSample;
                    schema.get(animSample, ss);
                    const Alembic::Abc::P3fArraySamplePtr& positions = animSample.getPositions();
                    if (!positions || positions->size() != numVerts) continue;
                    const float* posPtrAnim = reinterpret_cast<const float*>(positions->get());
                    _imp->vertexSamples[s].resize(numVerts * 3);
                    std::memcpy(_imp->vertexSamples[s].data(), posPtrAnim,
                                numVerts * 3 * sizeof(float));
                    if (std::getenv("NATRON_DEBUG_GEOIO") && (s == 0 || s == 1 || s == 20)) {
                        std::fprintf(stderr, "[RG-ABC1] preload sample %u v0=(%.4f,%.4f,%.4f)\n",
                                     (unsigned)s, posPtrAnim[0], posPtrAnim[1], posPtrAnim[2]);
                    }
                }
            }

            // Read UVs — guarded manual expansion (readAlembicUvParamSel);
            // getExpanded reads OOB on malformed per-sample UV indices.
            IV2fGeomParam uvParam = schema.getUVsParam();
            if (uvParam.valid()) {
                readAlembicUvParam(uvParam, mesh.get());
            }

        } else if (isSubD) {
            ISubD subdMesh(obj);
            ISubDSchema schema = subdMesh.getSchema();
            ISubDSchema::Sample sample;
            schema.get(sample);

            const void* posPtr     = sample.getPositions()->get();
            size_t      numVerts   = sample.getPositions()->size();
            const void* idxPtr     = sample.getFaceIndices()->get();
            size_t      numIdx     = sample.getFaceIndices()->size();
            const void* cntPtr     = sample.getFaceCounts()->get();
            size_t      numFaces   = sample.getFaceCounts()->size();

            readMeshArrays(posPtr, numVerts, idxPtr, numIdx, cntPtr, numFaces, mesh.get());

            // Pre-load all vertex samples (same logic as the PolyMesh branch).
            const size_t numVertSamples = schema.getNumSamples();
            if (numVertSamples > 1) {
                _imp->hasAnimatedVerts = true;
                _imp->numVertexSamples = numVertSamples;
                _imp->vertexSamples.assign(numVertSamples, std::vector<float>());
                for (size_t s = 0; s < numVertSamples; ++s) {
                    Alembic::Abc::ISampleSelector ss((Alembic::Abc::index_t)s);
                    ISubDSchema::Sample animSample;
                    schema.get(animSample, ss);
                    const Alembic::Abc::P3fArraySamplePtr& positions = animSample.getPositions();
                    if (!positions || positions->size() != numVerts) continue;
                    const float* posPtrAnim = reinterpret_cast<const float*>(positions->get());
                    _imp->vertexSamples[s].resize(numVerts * 3);
                    std::memcpy(_imp->vertexSamples[s].data(), posPtrAnim,
                                numVerts * 3 * sizeof(float));
                }
            }

            // Read UVs from SubD
            IV2fGeomParam uvParam = schema.getUVsParam();
            if (uvParam.valid()) {
                readAlembicUvParam(uvParam, mesh.get());
            }

        } else {
            setPersistentMessage(eMessageTypeError, "Object is not a supported mesh type: " + selectedPath);
            return;
        }

        // --- Read Xforms: full ancestor chain (see composeAbcXformChain) ---
        _imp->hasAnimatedXform = false;
        _imp->numXformSamples = 0;
        _imp->xformMatrices.clear();

        IObject parent = obj.getParent();
        if (parent.valid() && IXform::matches(parent.getHeader())) {
            IXform xform(parent);
            IXformSchema xSchema = xform.getSchema();
            size_t numSamples = xSchema.getNumSamples();

            if (numSamples > 0) {
                // Walk the whole ancestor chain (direct parent first).
                std::vector<IObject> xfChain;
                {
                    IObject walk = parent;
                    while (walk.valid() && IXform::matches(walk.getHeader())) {
                        xfChain.push_back(walk);
                        walk = walk.getParent();
                    }
                }
                Alembic::AbcCoreAbstract::TimeSamplingPtr parentTs =
                    xSchema.getTimeSampling();

                _imp->numXformSamples = numSamples;
                _imp->hasAnimatedXform = (numSamples > 1);
                _imp->xformMatrices.assign(numSamples * 16, 0.0f);
                for (size_t s = 0; s < numSamples; ++s) {
                    const double t = parentTs
                        ? parentTs->getSampleTime((Alembic::AbcCoreAbstract::index_t)s)
                        : (double)s;
                    composeAbcXformChain(xfChain, t, &_imp->xformMatrices[s * 16]);
                }

                // Set frame 0 transform on the mesh
                std::memcpy(mesh->transform, _imp->xformMatrices.data(), 16 * sizeof(float));
            }
        }

        if (_imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue()) {
            reverseMeshWinding(*mesh);
        }

        // --- Store result ---
        trace.step("storing result");
        _lastMeshData = mesh;
        _imp->loadedFilePath = path;
        _imp->loadedObjectPath = selectedPath;

        // --- Update info string ---
        std::ostringstream ss;
        ss << "Object: " << selectedPath
           << " | Vertices: " << mesh->numVertices
           << " | Faces: " << mesh->numFaces;
        _imp->info.lock()->setValue(ss.str());

        clearPersistentMessage(false);

    } catch (const std::exception& e) {
        setPersistentMessage(eMessageTypeError, std::string("Alembic error: ") + e.what());
    } catch (...) {
        setPersistentMessage(eMessageTypeError, "Unknown error loading Alembic file.");
    }
#else
    Q_UNUSED(path);
    setPersistentMessage(eMessageTypeError, "Alembic support not available.");
#endif
}

// ---------------------------------------------------------------------------
// OBJ (Wavefront) loading
// ---------------------------------------------------------------------------

namespace {

// ---- zero-allocation text scanning helpers --------------------------------
// The old core built a std::istringstream per line and a std::string (+up to
// three substr) per face-vertex token — on RealMesh/RealFlow exports that is
// ~2M allocations for a 127k-vertex frame and made OBJ sequence parsing
// ~5x slower than the binary FBX/Alembic paths (visible while scrubbing the
// 3D viewport). These helpers parse out of a whole-file buffer instead.

inline bool objIsWs(char c)
{
    return c == ' ' || c == '\t';
}

// Token-bounded float: copy into a stack buffer and use the C scanner.
// strtof is locale-bound exactly like the previous istringstream extraction
// was (the app forces LC_NUMERIC=C at startup), so no new dependency.
inline bool
objScanFloatTok(const char* b, const char* e, float* out)
{
    const size_t n = (size_t)(e - b);
    char tmp[64];
    if (n == 0 || n >= sizeof(tmp)) {
        return false;
    }
    std::memcpy(tmp, b, n);
    tmp[n] = '\0';
    char* pe = nullptr;
    const float v = std::strtof(tmp, &pe);
    if (pe == tmp) {
        return false;
    }
    *out = v;
    return true;
}

inline bool
objScanIntTok(const char* b, const char* e, int* out)
{
    const size_t n = (size_t)(e - b);
    char tmp[24];
    if (n == 0 || n >= sizeof(tmp)) {
        return false;
    }
    std::memcpy(tmp, b, n);
    tmp[n] = '\0';
    char* pe = nullptr;
    const long v = std::strtol(tmp, &pe, 10);
    if (pe == tmp) {
        return false;
    }
    *out = (int)v;
    return true;
}

// Skip whitespace then scan ONE float token; moves *c past the token.
inline bool
objNextFloat(const char** c, const char* le, float* out)
{
    const char* p = *c;
    while (p < le && objIsWs(*p)) ++p;
    const char* t = p;
    while (t < le && !objIsWs(*t)) ++t;
    *c = t;
    return objScanFloatTok(p, t, out);
}

struct ObjGroup
{
    std::string name;
    std::vector<int>   faceIndicesV;   // position index per face-vertex
    std::vector<int>   faceCounts;     // verts per face
    std::vector<float> uvs;            // u,v per face-vertex (0,0 if no vt)
    bool hasUVs = false;
};

// Line-parse an OBJ file into positions / texCoords / groups (the parse core
// of ReadGeo::loadObjGeo). Reads the whole file into one buffer and scans
// zero-copy: per-line memchr, fixed tag dispatch, stack-buffer float/int
// conversion, and no per-token strings in the face loop ("v 1.23"-style
// lines dominate these files). Returns false with *err
// filled when the file cannot be opened or holds no geometry. Used both by
// the single-file load and by the file-sequence frame builder
// (see buildObjSeqFrame).
bool
parseObjGroups(const std::string& path,
               std::vector<float>* positions,
               std::vector<float>* texCoords,
               std::vector<ObjGroup>* groups,
               std::string* err)
{
    // Whole-file read: single allocation beats the getline churn of the
    // previous io-streams implementation.
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in.is_open()) {
        *err = "Cannot open file: " + path;
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streampos fsize = in.tellg();
    std::string buf;
    if (fsize > 0) {
        buf.resize((size_t)fsize);
        in.seekg(0, std::ios::beg);
        in.read(&buf[0], fsize);
        buf.resize((size_t)in.gcount());
    }

    groups->reserve(4);
    groups->push_back(ObjGroup{}); // implicit default group
    groups->back().name = "default";

    bool firstLine = true;
    const char* p = buf.data();
    const char* end = buf.data() + buf.size();

    while (p < end) {
        const char* nl = (const char*)std::memchr(p, '\n', (size_t)(end - p));
        const char* le = nl ? nl : end;
        if (le > p && le[-1] == '\r') --le;
        // Skip leading whitespace before the tag.
        const char* c = p;
        while (c < le && objIsWs(*c)) ++c;
        p = nl ? nl + 1 : end; // advance the line cursor up front

        // UTF-8 BOM of the first line.
        if (firstLine && le - c >= 3 &&
            (unsigned char)c[0] == 0xEF &&
            (unsigned char)c[1] == 0xBB &&
            (unsigned char)c[2] == 0xBF) {
            c += 3;
        }
        firstLine = false;

        // Tag token.
        const char* te = c;
        while (te < le && !objIsWs(*te)) ++te;
        const size_t tlen = (size_t)(te - c);

        if (tlen == 1 && c[0] == 'v') {
            float x = 0, y = 0, z = 0;
            const char* t = te;
            objNextFloat(&t, le, &x);
            objNextFloat(&t, le, &y);
            objNextFloat(&t, le, &z);
            positions->push_back(x);
            positions->push_back(y);
            positions->push_back(z);
        } else if (tlen == 2 && c[0] == 'v' && c[1] == 't') {
            float u = 0, v = 0;
            const char* t = te;
            objNextFloat(&t, le, &u);
            objNextFloat(&t, le, &v);
            texCoords->push_back(u);
            texCoords->push_back(v);
        } else if (tlen == 2 && c[0] == 'v' && c[1] == 'n') {
            // Normals: ignored (MeshData has no normals field).
        } else if (tlen == 1 && (c[0] == 'g' || c[0] == 'o')) {
            // Start a new group if the current one has already received faces.
            if (!groups->back().faceCounts.empty()) {
                groups->push_back(ObjGroup{});
            }
            const char* nb = te;
            while (nb < le && objIsWs(*nb)) ++nb;
            const char* ne = nb;
            while (ne < le && !objIsWs(*ne)) ++ne;
            const std::string name(nb, ne);
            groups->back().name = name.empty() ? "unnamed" : name;
        } else if (tlen == 1 && c[0] == 'f') {
            ObjGroup& g = groups->back();
            int faceVerts = 0;
            const int posCount = (int)(positions->size() / 3);
            const int vtCount  = (int)(texCoords->size() / 2);
            // Face-vertex tokens: "v", "v/vt", "v//vn", "v/vt/vn" — 1-based,
            // negative indices relative-from-end (same resolution as the old
            // parseObjFaceToken, without the per-token substr).
            const char* t0 = te;
            while (t0 < le) {
                while (t0 < le && objIsWs(*t0)) ++t0;
                if (t0 >= le) break;
                const char* t1 = t0;
                while (t1 < le && !objIsWs(*t1)) ++t1;

                int v = -1, vt = -1;
                const char* s1 = (const char*)std::memchr(t0, '/', (size_t)(t1 - t0));
                if (!s1) {
                    int iv;
                    if (objScanIntTok(t0, t1, &iv)) {
                        v = (iv == 0) ? -1 : (iv > 0
                                    ? ((iv <= posCount) ? (iv - 1) : -1)
                                    : ((-iv <= posCount) ? (posCount + iv) : -1));
                    }
                } else {
                    int iv;
                    if (objScanIntTok(t0, s1, &iv)) {
                        v = (iv == 0) ? -1 : (iv > 0
                                    ? ((iv <= posCount) ? (iv - 1) : -1)
                                    : ((-iv <= posCount) ? (posCount + iv) : -1));
                    }
                    const char* s2 = (const char*)std::memchr(s1 + 1, '/', (size_t)(t1 - (s1 + 1)));
                    if (!s2) {
                        if (t1 > s1 + 1 && objScanIntTok(s1 + 1, t1, &iv)) {
                            vt = (iv == 0) ? -1 : (iv > 0
                                        ? ((iv <= vtCount) ? (iv - 1) : -1)
                                        : ((-iv <= vtCount) ? (vtCount + iv) : -1));
                        }
                    } else {
                        if (s2 > s1 + 1 && objScanIntTok(s1 + 1, s2, &iv)) {
                            vt = (iv == 0) ? -1 : (iv > 0
                                        ? ((iv <= vtCount) ? (iv - 1) : -1)
                                        : ((-iv <= vtCount) ? (vtCount + iv) : -1));
                        }
                    }
                }

                if (v >= 0) {
                    g.faceIndicesV.push_back(v);
                    if (vt >= 0 && vt < vtCount) {
                        g.uvs.push_back((*texCoords)[vt * 2 + 0]);
                        g.uvs.push_back((*texCoords)[vt * 2 + 1]);
                        g.hasUVs = true;
                    } else {
                        g.uvs.push_back(0.0f);
                        g.uvs.push_back(0.0f);
                    }
                    ++faceVerts;
                }
                t0 = t1;
            }
            if (faceVerts >= 3) g.faceCounts.push_back(faceVerts);
        }
        // Other tags (s, mtllib, usemtl, ...) deliberately ignored.
    }

    // Drop empty groups (e.g. the implicit "default" if all faces went into a named group).
    groups->erase(std::remove_if(groups->begin(), groups->end(),
                                 [](const ObjGroup& g){ return g.faceCounts.empty(); }),
                  groups->end());

    if (groups->empty() || positions->empty()) {
        *err = "No geometry found in " + path;
        return false;
    }

    return true;
}

// Build the MeshData payload for one parsed group (the mesh core of
// ReadGeo::loadObjGeo): global vertex positions, the group's faces, per
// face-vertex uvs, the wireframe edge list and an identity transform (the
// node's own T/R/S knobs handle placement downstream).
void
buildObjGroupMeshData(const std::vector<float>& positions,
                      const ObjGroup& chosen,
                      MeshData* mesh)
{
    mesh->vertices = positions; // global vertex positions
    mesh->numVertices = positions.size() / 3;
    mesh->faceIndices = chosen.faceIndicesV;
    mesh->faceCounts  = chosen.faceCounts;
    mesh->numFaces    = chosen.faceCounts.size();
    if (chosen.hasUVs) {
        mesh->uvs = chosen.uvs;
        mesh->hasUVs = true;
        mesh->texCoordComponents = 2;
    }

    // --- Edge list for wireframe drawing ---
    // For each face emit boundary edges (vi, vi+1) and closing (last, first).
    size_t off = 0;
    const int nv = (int)mesh->numVertices;
    for (size_t f = 0; f < mesh->faceCounts.size(); ++f) {
        const int c = mesh->faceCounts[f];
        if (c < 2 || off + (size_t)c > mesh->faceIndices.size()) {
            off += (size_t)std::max(0, c);
            continue;
        }
        for (int i = 0; i < c; ++i) {
            const int a = mesh->faceIndices[off + i];
            const int b = mesh->faceIndices[off + ((i + 1) % c)];
            if (a >= 0 && a < nv && b >= 0 && b < nv) {
                mesh->edgeIndices.push_back(a);
                mesh->edgeIndices.push_back(b);
            }
        }
        off += (size_t)c;
    }

    for (int i = 0; i < 16; ++i) mesh->transform[i] = (i % 5 == 0) ? 1.0f : 0.0f;
}

// OBJ multi-emit parser: one root-level mesh node per Wavefront group — the
// flat hierarchy an .obj carries (no transforms anywhere). Each piece gets
// the group's vertices PRUNED out of the file's global pool (the archive
// machinery indexes piece-local vertices: skinning/morph/bake code assumes
// indices into the entry's own payload). UVs are per face-corner, parallel
// to the face list — untouched by the vertex remap. Edges rebuild from the
// remapped indices so the wireframe stays correct.
bool
parseObjArchiveMulti(const std::string& path, GeoArchiveResult* out, std::string* err)
{
    std::vector<float> positions;
    std::vector<float> texCoords;
    std::vector<ObjGroup> groups;
    if (!parseObjGroups(path, &positions, &texCoords, &groups, err)) {
        return false;
    }
    if (groups.empty()) {
        *err = "No geometry found in " + path;
        return false;
    }

    *out = GeoArchiveResult();
    GeoArchiveResult& data = *out;
    data.meshes.resize(groups.size());
    data.nodes.resize(groups.size());

    for (std::size_t k = 0; k < groups.size(); ++k) {
        MeshDataPtr mesh(new MeshData);
        buildObjGroupMeshData(positions, groups[k], mesh.get());

        // Vertex prune: face-index walk marking used positions, then remap
        // the face + edge indices in place. Unused positions drop entirely.
        std::vector<int> remap((size_t)mesh->numVertices, -1);
        std::vector<float> pruned;
        for (size_t fi = 0; fi < mesh->faceIndices.size(); ++fi) {
            const int v = mesh->faceIndices[fi];
            if (v < 0 || v >= (int)remap.size()) continue;
            if (remap[(size_t)v] < 0) {
                remap[(size_t)v] = (int)(pruned.size() / 3);
                pruned.push_back(positions[(size_t)v * 3 + 0]);
                pruned.push_back(positions[(size_t)v * 3 + 1]);
                pruned.push_back(positions[(size_t)v * 3 + 2]);
            }
            mesh->faceIndices[fi] = remap[(size_t)v];
        }
        for (size_t ei = 0; ei < mesh->edgeIndices.size(); ++ei) {
            const int e = mesh->edgeIndices[ei];
            mesh->edgeIndices[ei] =
                (e >= 0 && e < (int)remap.size()) ? remap[(size_t)e] : 0;
        }
        mesh->vertices.swap(pruned);
        mesh->numVertices = (int)(mesh->vertices.size() / 3);

        GeoArchiveMeshData md;
        md.mesh = mesh;
        data.meshes[k] = md;

        GeoArchiveNodeData& nd = data.nodes[k];
        nd.name = groups[k].name;
        nd.fullPath = "/" + groups[k].name;
        nd.parentIndex = -1;   // flat: every group attaches to the archive root
        nd.isMesh = true;
        nd.meshIndex = (int)k;
        geoArchiveMatIdentity(nd.localMatrix); // hasTrs=false → serves this
    }

    data.ok = true;
    return true;
}

} // anon (obj helpers + obj archive parse)

// ================= Alembic multi-emit engine ================================
// (ReadGeo-local copy of the ReadAlembicArchive model — deliberately NOT
// shared code, same ODR rule as the RGEntryMaterialAdapter: the legacy node
// keeps its own implementation and names, so no header coupling and no
// CMake change.)

namespace {

// Read sample 0 of an IPolyMesh into a fresh MeshDataPtr (the
// ReadAlembicArchive::readPolyMeshSample0 logic).
MeshDataPtr
rgAbcReadPolyMeshSample0(const Alembic::AbcGeom::IPolyMesh& polyMesh)
{
    using namespace Alembic::AbcGeom;

    IPolyMeshSchema schema = polyMesh.getSchema();
    if (schema.getNumSamples() == 0) return MeshDataPtr();

    IPolyMeshSchema::Sample sample;
    schema.get(sample, ISampleSelector((Alembic::AbcCoreAbstract::index_t)0));

    Alembic::Abc::P3fArraySamplePtr positions = sample.getPositions();
    Alembic::Abc::Int32ArraySamplePtr faceIndices = sample.getFaceIndices();
    Alembic::Abc::Int32ArraySamplePtr faceCounts = sample.getFaceCounts();
    if (!positions || !faceIndices || !faceCounts) return MeshDataPtr();

    const std::size_t numVerts = positions->size();
    const std::size_t numFaceIdx = faceIndices->size();
    const std::size_t numFaces = faceCounts->size();
    if (numVerts == 0 || numFaceIdx == 0 || numFaces == 0) return MeshDataPtr();

    MeshDataPtr mesh = std::make_shared<MeshData>();
    readMeshArrays(positions->get(), numVerts,
                   faceIndices->get(), numFaceIdx,
                   faceCounts->get(), numFaces,
                   mesh.get());
    if (mesh->numVertices == 0 || mesh->faceIndices.empty()) return MeshDataPtr();

    IV2fGeomParam uvParam = schema.getUVsParam();
    if (uvParam.valid()) {
        // Guarded manual expansion — see readAlembicUvParamSel; getExpanded
        // reads OOB on malformed per-sample UV indices.
        readAlembicUvParamSel(uvParam,
                              ISampleSelector((Alembic::AbcCoreAbstract::index_t)0),
                              mesh.get());
    }

    // Local transform stays identity — the parent IXform's transform is
    // handled by the SceneGraph parent chain.
    return mesh;
}

// Full standalone payload for one PolyMesh sample (varying-topology meshes:
// each sample's positions AND topology are read fresh; edges built by
// readMeshArrays, UVs via the guarded expansion).
MeshDataPtr
rgAbcReadPolyMeshSample(const Alembic::AbcGeom::IPolyMesh& polyMesh,
                        std::size_t sampleIndex)
{
    using namespace Alembic::AbcGeom;

    IPolyMeshSchema schema = polyMesh.getSchema();
    if (sampleIndex >= schema.getNumSamples()) return MeshDataPtr();

    Alembic::Abc::ISampleSelector ss((Alembic::AbcCoreAbstract::index_t)sampleIndex);
    IPolyMeshSchema::Sample sample;
    schema.get(sample, ss);

    Alembic::Abc::P3fArraySamplePtr positions = sample.getPositions();
    Alembic::Abc::Int32ArraySamplePtr faceIndices = sample.getFaceIndices();
    Alembic::Abc::Int32ArraySamplePtr faceCounts = sample.getFaceCounts();
    if (!positions || !faceIndices || !faceCounts) return MeshDataPtr();
    if (positions->size() == 0 || faceIndices->size() == 0 || faceCounts->size() == 0) {
        return MeshDataPtr();
    }

    MeshDataPtr mesh = std::make_shared<MeshData>();
    readMeshArrays(positions->get(), positions->size(),
                   faceIndices->get(), faceIndices->size(),
                   faceCounts->get(), faceCounts->size(),
                   mesh.get());
    if (mesh->numVertices == 0 || mesh->faceIndices.empty()) return MeshDataPtr();

    IV2fGeomParam uvParam = schema.getUVsParam();
    if (uvParam.valid()) {
        readAlembicUvParamSel(uvParam, ss, mesh.get());
    }
    return mesh;
}

// Continuous sample index for one sampled entry list — the legacy
// time→sample mapping (timeMode 0: native frame indexing with edge clamp;
// timeMode 1 + known source fps: nearest abc-time bracket as a fractional
// index for sub-frame interpolation).
double
rgAbcSampleIndexContinuous(const std::vector<double>& sampleTimes, std::size_t N,
                           double time, int frameOffset, int timeMode,
                           double sourceFps, double projectFps)
{
    if (N == 0) return 0.0;
    double tCont = 0.0;
    if (timeMode == 1 && sourceFps > 0.0 && sampleTimes.size() == N) {
        const double abcTimeWanted = (time - 1.0 - (double)frameOffset) / projectFps;
        int idx0 = 0;
        for (int i = 0; i + 1 < (int)N; ++i) {
            if (sampleTimes[i] <= abcTimeWanted &&
                abcTimeWanted <= sampleTimes[i + 1]) {
                idx0 = i;
                break;
            }
            if (abcTimeWanted < sampleTimes[i]) break;
            idx0 = i;
        }
        const int idx1 = std::min(idx0 + 1, (int)N - 1);
        const double t0 = sampleTimes[idx0];
        const double t1 = sampleTimes[idx1];
        const double span = (t1 - t0);
        const double alpha = (span > 1e-12)
            ? std::max(0.0, std::min(1.0, (abcTimeWanted - t0) / span))
            : 0.0;
        tCont = (double)idx0 + alpha;
    } else {
        tCont = time - 1.0 - (double)frameOffset;
        if (tCont < 0.0) tCont = 0.0;
        if (tCont > (double)(N - 1)) tCont = (double)(N - 1);
    }
    return tCont;
}

// The entry's local matrix at Natron `time` (the legacy getSceneNodeAt
// entryLocalAt logic — nearest round sample in frame mode; interpolated
// bracket in time mode; Imath::M44d → column-major).
void
rgAbcEntryLocalAt(const RgAbcEntry& ej, double time, int frameOffset,
                  int timeMode, double sourceFps, double projectFps, float out[16])
{
    std::memset(out, 0, 16 * sizeof(float));
    out[0] = out[5] = out[10] = out[15] = 1.0f;
    if (ej.sampleMatrices.empty()) return;

    const std::size_t N = ej.sampleMatrices.size();
    double tCont = 0.0;
    if (timeMode == 1 && sourceFps > 0.0 && ej.sampleTimes.size() == N) {
        const double abcTimeWanted = (time - 1.0 - (double)frameOffset) / projectFps;
        int idx0 = 0;
        for (int i = 0; i + 1 < (int)N; ++i) {
            if (ej.sampleTimes[i] <= abcTimeWanted &&
                abcTimeWanted <= ej.sampleTimes[i + 1]) {
                idx0 = i;
                break;
            }
            if (abcTimeWanted < ej.sampleTimes[i]) break;
            idx0 = i;
        }
        const int idx1 = std::min(idx0 + 1, (int)N - 1);
        const double t0 = ej.sampleTimes[idx0];
        const double t1 = ej.sampleTimes[idx1];
        const double span = (t1 - t0);
        const double alpha = (span > 1e-12)
            ? std::max(0.0, std::min(1.0, (abcTimeWanted - t0) / span))
            : 0.0;
        tCont = (double)idx0 + alpha;
    } else {
        tCont = time - 1.0 - (double)frameOffset;
        if (tCont < 0.0) tCont = 0.0;
        if (tCont > (double)(N - 1)) tCont = (double)(N - 1);
    }

    const int idx0 = (int)std::floor(tCont);
    const int idx1 = (int)std::min(idx0 + 1, (int)N - 1);
    const double alpha = tCont - (double)idx0;
    const Imath::M44d& m0 = ej.sampleMatrices[idx0];
    const Imath::M44d& m1 = ej.sampleMatrices[idx1];
    // Imath stores M_col with row-major memory: out[col*4 + row] = m[col][row].
    if (idx0 == idx1 || alpha < 1e-9) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                out[c * 4 + r] = (float)m0[c][r];
    } else {
        const double oneMinusA = 1.0 - alpha;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                out[c * 4 + r] = (float)(m0[c][r] * oneMinusA + m1[c][r] * alpha);
    }
}

// The mesh entry's payload at `time` (the legacy getMeshDataAt logic —
// in-place vertex mutation documented in ReadAlembicArchive; bracket-
// interpolated sub-frame for motion blur).
MeshDataPtr
rgAbcMeshAt(RgAbcEntry& e, double time, int frameOffset,
            int timeMode, double sourceFps, double projectFps)
{
    if (!e.isMesh) return MeshDataPtr();

    // Varying topology: serve the nearest sample's standalone payload (no
    // interpolation — bracketing samples have different vertex/index counts).
    if (time >= 0.0 && e.hasVaryingTopology && !e.varyingSamples.empty()) {
        const int N = (int)e.varyingSamples.size();
        const double tCont = rgAbcSampleIndexContinuous(e.vertexSampleTimes,
                                                        (std::size_t)N,
                                                        time, frameOffset, timeMode,
                                                        sourceFps, projectFps);
        int idx = (int)std::floor(tCont);
        if (idx < 0) idx = 0;
        if (idx > N - 1) idx = N - 1;
        if (e.varyingSamples[idx]) {
            return e.varyingSamples[idx];
        }
        // Sample payload unavailable — hold the rest (sample-0) payload.
        return e.meshData;
    }

    if (time >= 0.0 && e.hasAnimatedVerts && !e.vertexSamples.empty() && e.meshData) {
        const int N = (int)e.vertexSamples.size();
        const double tCont = rgAbcSampleIndexContinuous(e.vertexSampleTimes,
                                                        (std::size_t)N,
                                                        time, frameOffset, timeMode,
                                                        sourceFps, projectFps);
        const int idx0 = (int)std::floor(tCont);
        const int idx1 = std::min(idx0 + 1, N - 1);
        const double alpha = tCont - (double)idx0;
        const std::vector<float>& s0 = e.vertexSamples[idx0];
        const std::vector<float>& s1 = e.vertexSamples[idx1];

        if (!s0.empty() && s0.size() == e.meshData->vertices.size()) {
            // Vertices are rewritten in place: bump the version stamp so the
            // viewport's GPU mesh cache and the group bounding-box cache
            // re-upload / re-scan instead of showing a stale frame (the
            // ReadAlembicArchive rule — the ported rgAbcMeshAt lost it).
            bumpMeshVersion(*e.meshData);
            if (idx0 == idx1 || alpha < 1e-9) {
                std::memcpy(e.meshData->vertices.data(), s0.data(),
                            s0.size() * sizeof(float));
            } else if (s1.size() == s0.size()) {
                const float a = (float)alpha;
                const float oneMinusA = 1.0f - a;
                float* dst = e.meshData->vertices.data();
                const float* src0 = s0.data();
                const float* src1 = s1.data();
                const std::size_t n = s0.size();
                for (std::size_t k = 0; k < n; ++k) {
                    dst[k] = src0[k] * oneMinusA + src1[k] * a;
                }
            } else {
                // Topology mismatch between brackets: fall back to the lower
                // sample.
                std::memcpy(e.meshData->vertices.data(), s0.data(),
                            s0.size() * sizeof(float));
            }
        }
    }

    return e.meshData;
}

// Root-down chain world matrix (the legacy getEntryWorldMatrix logic).
void
rgAbcEntryWorldAt(const std::vector<RgAbcEntry>& entries, int srcIdx, double time,
                  int frameOffset, int timeMode, double sourceFps, double projectFps,
                  float outWorld[16])
{
    for (int i = 0; i < 16; ++i) outWorld[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    if (srcIdx < 0 || srcIdx >= (int)entries.size()) return;

    std::vector<int> chain;
    int cur = srcIdx;
    while (cur >= 0 && cur < (int)entries.size()) {
        chain.push_back(cur);
        cur = entries[cur].parentIndex;
    }

    for (int ci = (int)chain.size() - 1; ci >= 0; --ci) {
        float local[16];
        rgAbcEntryLocalAt(entries[chain[ci]], time, frameOffset, timeMode,
                          sourceFps, projectFps, local);

        // outWorld = outWorld * local (column-major).
        float r[16];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    sum += outWorld[k * 4 + row] * local[col * 4 + k];
                }
                r[col * 4 + row] = sum;
            }
        }
        std::memcpy(outWorld, r, sizeof(r));
    }
}

// Recursive archive walker (the ReadAlembicArchive::walkObjectRecursive logic).
void
rgAbcWalkObject(const Alembic::AbcGeom::IObject& obj,
                const std::string& parentPath,
                int parentEntryIndex,
                std::vector<RgAbcEntry>& entries)
{
    using namespace Alembic::AbcGeom;

    const std::string fullPath = parentPath.empty()
        ? std::string("/") + obj.getName()
        : parentPath + "/" + obj.getName();

    int thisEntryIndex = -1;

    if (IXform::matches(obj.getHeader())) {
        IXform xf(obj, Alembic::Abc::kWrapExisting);
        IXformSchema& schema = xf.getSchema();
        const std::size_t numSamples = schema.getNumSamples();
        Alembic::AbcCoreAbstract::TimeSamplingPtr ts = schema.getTimeSampling();

        RgAbcEntry e;
        e.fullPath = fullPath;
        e.name = obj.getName();
        e.parentIndex = parentEntryIndex;
        e.isMesh = false;
        e.sampleTimes.reserve(numSamples);
        e.sampleMatrices.reserve(numSamples);
        for (std::size_t i = 0; i < numSamples; ++i) {
            const double t = ts ? ts->getSampleTime((Alembic::AbcCoreAbstract::index_t)i) : 0.0;
            XformSample xs;
            schema.get(xs, ISampleSelector((Alembic::AbcCoreAbstract::index_t)i));
            e.sampleTimes.push_back(t);
            e.sampleMatrices.push_back(xs.getMatrix());
        }
        thisEntryIndex = (int)entries.size();
        entries.push_back(e);
    } else if (IPolyMesh::matches(obj.getHeader())) {
        // Sample 0 as rest pose, then pre-load all remaining vertex samples
        // (topology assumed constant — the standard Maya/Blender/Houdini
        // export). The parent IXform's animation drives positioning via the
        // SceneGraph parent chain; vertex animation handled by the sampler.
        IPolyMesh polyMesh(obj, Alembic::Abc::kWrapExisting);
        RgAbcEntry e;
        e.fullPath = fullPath;
        e.name = obj.getName();
        e.parentIndex = parentEntryIndex;
        e.isMesh = true;
        e.meshData = rgAbcReadPolyMeshSample0(polyMesh);

        if (e.meshData && e.meshData->numVertices > 0) {
            IPolyMeshSchema schema = polyMesh.getSchema();
            const std::size_t numVertSamples = schema.getNumSamples();
            if (numVertSamples > 1) {
                Alembic::AbcCoreAbstract::TimeSamplingPtr ts = schema.getTimeSampling();
                e.hasAnimatedVerts = true;
                e.vertexSamples.assign(numVertSamples, std::vector<float>());
                e.vertexSampleTimes.reserve(numVertSamples);
                for (std::size_t s = 0; s < numVertSamples; ++s) {
                    const double t = ts ? ts->getSampleTime((Alembic::AbcCoreAbstract::index_t)s) : (double)s;
                    e.vertexSampleTimes.push_back(t);
                }
                // Peek pass: per-sample vertex counts pick the animation
                // model. Constant topology (the standard Maya/Blender/Houdini
                // export) interpolates positions in place against the
                // sample-0 payload; growing topology (RealFlow stitched
                // exports) needs full standalone payloads served
                // nearest-sample.
                bool topologyConstant = true;
                for (std::size_t s = 0; s < numVertSamples; ++s) {
                    Alembic::Abc::ISampleSelector ss((Alembic::AbcCoreAbstract::index_t)s);
                    IPolyMeshSchema::Sample peek;
                    schema.get(peek, ss);
                    Alembic::Abc::P3fArraySamplePtr peekPos = peek.getPositions();
                    if (!peekPos || peekPos->size() != e.meshData->numVertices) {
                        topologyConstant = false;
                        break;
                    }
                }
                if (topologyConstant) {
                    const std::size_t expectedFloats = (std::size_t)e.meshData->numVertices * 3;
                    for (std::size_t s = 0; s < numVertSamples; ++s) {
                        Alembic::Abc::ISampleSelector ss((Alembic::AbcCoreAbstract::index_t)s);
                        IPolyMeshSchema::Sample animSample;
                        schema.get(animSample, ss);
                        Alembic::Abc::P3fArraySamplePtr positions = animSample.getPositions();
                        if (!positions || positions->size() != e.meshData->numVertices) continue;
                        const float* posPtr = reinterpret_cast<const float*>(positions->get());
                        e.vertexSamples[s].resize(expectedFloats);
                        std::memcpy(e.vertexSamples[s].data(), posPtr,
                                    expectedFloats * sizeof(float));
                    }
                } else {
                    e.hasVaryingTopology = true;
                    e.varyingSamples.assign(numVertSamples, MeshDataPtr());
                    for (std::size_t s = 0; s < numVertSamples; ++s) {
                        e.varyingSamples[s] = rgAbcReadPolyMeshSample(polyMesh, s);
                    }
                }
            }
        }

        thisEntryIndex = (int)entries.size();
        entries.push_back(e);
    }
    // Cameras / lights / other types: skipped — they have their own dedicated readers.

    // Recurse: pass thisEntryIndex when one was created so deeper entries
    // attach to the nearest enclosing xform/mesh.
    const int childParent = (thisEntryIndex >= 0) ? thisEntryIndex : parentEntryIndex;
    for (std::size_t i = 0; i < obj.getNumChildren(); ++i) {
        rgAbcWalkObject(obj.getChild(i), fullPath, childParent, entries);
    }
}

// Parse one abc file into the flat entry list; source fps from the first
// uniformly-sampled entry (the legacy loadAlembicFile logic, minus knobs).
bool
rgAbcParse(const std::string& path, bool reverseNormals,
           std::vector<RgAbcEntry>* entries, double* sourceFps, std::string* err)
{
    using Alembic::AbcCoreFactory::IFactory;

    entries->clear();
    *sourceFps = 0.0;

    try {
        IFactory factory;
        Alembic::Abc::IArchive archive = factory.getArchive(path);
        if (!archive.valid()) {
            *err = std::string("Failed to open Alembic file: ") + path;
            return false;
        }

        Alembic::Abc::IObject top = archive.getTop();
        for (std::size_t i = 0; i < top.getNumChildren(); ++i) {
            rgAbcWalkObject(top.getChild(i), std::string(), -1, *entries);
        }

        if (entries->empty()) {
            *err = "No IXform/IPolyMesh entries in " + path;
            return false;
        }

        // Reverse Normals: flip every mesh entry's winding (applied at load
        // time so a knob toggle just re-runs the load). Varying-topology
        // samples are separate payloads — flip each (the alias check keeps a
        // shared sample-0 payload from being flipped twice).
        if (reverseNormals) {
            for (RgAbcEntry& e : *entries) {
                if (!e.isMesh) continue;
                if (e.meshData) {
                    reverseMeshWinding(*e.meshData);
                }
                for (MeshDataPtr& vm : e.varyingSamples) {
                    if (vm && vm != e.meshData) {
                        reverseMeshWinding(*vm);
                    }
                }
            }
        }

        for (std::size_t i = 0; i < entries->size(); ++i) {
            if ((*entries)[i].sampleTimes.size() >= 2) {
                const double dt = (*entries)[i].sampleTimes[1] - (*entries)[i].sampleTimes[0];
                if (dt > 0.0) {
                    *sourceFps = 1.0 / dt;
                    break;
                }
            }
        }
    } catch (const std::exception& e) {
        *err = std::string("Error reading Alembic file: ") + e.what();
        return false;
    }
    
    return true;
}

} // anon

void
ReadGeo::loadObjGeo(const std::string& path)
{
    std::vector<float> positions;
    std::vector<float> texCoords;
    std::vector<ObjGroup> groups;
    std::string err;
    if (!parseObjGroups(path, &positions, &texCoords, &groups, &err)) {
        setPersistentMessage(eMessageTypeError, err);
        return;
    }

    // --- Populate the Object dropdown ---
    _imp->geoPaths.clear();
    for (const ObjGroup& g : groups) _imp->geoPaths.push_back(g.name);

    KnobChoicePtr objKnob = _imp->objectPath.lock();
    int chosenIdx = 0;
    if (objKnob) {
        std::vector<ChoiceOption> entries;
        for (const std::string& n : _imp->geoPaths) {
            entries.push_back(ChoiceOption(n, "", ""));
        }
        objKnob->populateChoices(entries);
        chosenIdx = objKnob->getValue();
        if (chosenIdx < 0 || chosenIdx >= (int)groups.size()) {
            chosenIdx = 0;
            objKnob->setValue(0);
        }
    }

    const ObjGroup& chosen = groups[chosenIdx];

    // --- Build MeshData for the chosen group ---
    MeshDataPtr mesh(new MeshData);
    buildObjGroupMeshData(positions, chosen, mesh.get());

    if (_imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue()) {
        reverseMeshWinding(*mesh);
    }

    // --- Store result ---
    _lastMeshData = mesh;
    _imp->loadedFilePath = path;
    _imp->loadedObjectPath = chosen.name;

    // --- Update info string ---
    std::ostringstream ss;
    ss << "OBJ: " << chosen.name
       << " | Vertices: " << mesh->numVertices
       << " | Faces: " << mesh->numFaces
       << " | Groups: " << groups.size()
       << " | UVs: " << (mesh->hasUVs ? "yes" : "no");
    _imp->info.lock()->setValue(ss.str());

    clearPersistentMessage(false);
}

// ---------------------------------------------------------------------------
// File-sequence frame builders (one file per frame, '#' pattern)
// ---------------------------------------------------------------------------

bool
ReadGeo::buildObjSeqFrame(int frame, MeshData* out, std::string* err) const
{
    if (!out || !err) {
        return false;
    }
    std::map<int, std::string>::const_iterator pit = _imp->seq.files.find(frame);
    if (pit == _imp->seq.files.end()) {
        *err = "no file for frame " + std::to_string(frame);
        return false;
    }

    std::vector<float> positions;
    std::vector<float> texCoords;
    std::vector<ObjGroup> groups;
    if (!parseObjGroups(pit->second, &positions, &texCoords, &groups, err)) {
        return false;
    }

    // The frame file shares the reference's group layout: re-resolve the
    // dropdown's group by NAME and fall back to the first group on a
    // mismatch (renames between frames stay readable).
    KnobChoicePtr objKnob = _imp->objectPath.lock();
    int chosenIdx = objKnob ? objKnob->getValue() : 0;
    const std::string want = (chosenIdx >= 0 && chosenIdx < (int)_imp->geoPaths.size())
        ? _imp->geoPaths[chosenIdx] : std::string();
    int gi = 0;
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (groups[i].name == want) {
            gi = (int)i;
            break;
        }
    }

    buildObjGroupMeshData(positions, groups[gi], out);
    if (_imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue()) {
        reverseMeshWinding(*out);
    }
    return true;
}

bool
ReadGeo::buildAbcSeqFrame(int frame, MeshData* out, std::string* err) const
{
#ifdef NATRON_HAVE_ALEMBIC
    if (!out || !err) {
        return false;
    }
    std::map<int, std::string>::const_iterator pit = _imp->seq.files.find(frame);
    if (pit == _imp->seq.files.end()) {
        *err = "no file for frame " + std::to_string(frame);
        return false;
    }
    const std::string& path = pit->second;

    try {
        FILE* testF = fopen(path.c_str(), "rb");
        if (!testF) {
            *err = "Cannot open file: " + path;
            return false;
        }
        fclose(testF);

        Alembic::AbcCoreOgawa::ReadArchive reader;
        Alembic::AbcGeom::IArchive archive(reader, path);
        Alembic::AbcGeom::IObject top = archive.getTop();

        // Same object layout as the reference file: re-resolve the dropdown's
        // selection path and fall back to the first geo entry when missing.
        KnobChoicePtr objKnob = _imp->objectPath.lock();
        int selectedIdx = objKnob ? objKnob->getValue() : 0;
        if (selectedIdx < 0 || selectedIdx >= (int)_imp->geoPaths.size()) {
            selectedIdx = 0;
        }
        std::string selectedPath = _imp->geoPaths.empty() ? std::string()
                                                          : _imp->geoPaths[selectedIdx];
        // Fallback: find any poly/subd object in the frame file.
        if (selectedPath.empty()) {
            std::vector<std::string> found;
            for (size_t i = 0; i < top.getNumChildren(); ++i) {
                findGeoRecursive(top.getChild(i), std::string(), found);
            }
            if (found.empty()) {
                *err = "No geometry found in " + path;
                return false;
            }
            selectedPath = found.front();
        }

        Alembic::AbcGeom::IObject obj;
        if (!navigateToObject(top, selectedPath, obj)) {
            *err = "Object not found in sequence frame: " + selectedPath;
            return false;
        }

        // One sample per frame file: read the FIRST sample (schema.get() with
        // no selector). Topology is whatever this frame carries — nothing
        // shared with the reference.
        using namespace Alembic::AbcGeom;
        if (IPolyMesh::matches(obj.getHeader())) {
            IPolyMesh polyMesh(obj);
            IPolyMeshSchema schema = polyMesh.getSchema();
            IPolyMeshSchema::Sample sample;
            schema.get(sample);
            readMeshArrays(sample.getPositions()->get(), sample.getPositions()->size(),
                           sample.getFaceIndices()->get(), sample.getFaceIndices()->size(),
                           sample.getFaceCounts()->get(), sample.getFaceCounts()->size(),
                           out);
            IV2fGeomParam uvParam = schema.getUVsParam();
            if (uvParam.valid()) {
                readAlembicUvParam(uvParam, out);
            }
        } else if (ISubD::matches(obj.getHeader())) {
            ISubD subdMesh(obj);
            ISubDSchema schema = subdMesh.getSchema();
            ISubDSchema::Sample sample;
            schema.get(sample);
            readMeshArrays(sample.getPositions()->get(), sample.getPositions()->size(),
                           sample.getFaceIndices()->get(), sample.getFaceIndices()->size(),
                           sample.getFaceCounts()->get(), sample.getFaceCounts()->size(),
                           out);
            IV2fGeomParam uvParam = schema.getUVsParam();
            if (uvParam.valid()) {
                readAlembicUvParam(uvParam, out);
            }
        } else {
            *err = "Object is not a supported mesh type: " + selectedPath;
            return false;
        }

        // Frame transform: full ancestor xform chain (multi-emit composes
        // the whole chain — see composeAbcXformChain; per-frame files carry
        // their own samples, so every level selects its frame-0 sample).
        {
            std::vector<IObject> xfChain;
            IObject walk = obj.getParent();
            while (walk.valid() && IXform::matches(walk.getHeader())) {
                xfChain.push_back(walk);
                walk = walk.getParent();
            }
            if (!xfChain.empty()) {
                composeAbcXformChain(xfChain, 0.0, out->transform);
            }
        }

        if (_imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue()) {
            reverseMeshWinding(*out);
        }
        return true;

    } catch (const std::exception& e) {
        *err = std::string("Alembic error: ") + e.what();
        return false;
    } catch (...) {
        *err = "Unknown Alembic error.";
        return false;
    }
#else
    (void)frame;
    (void)out;
    if (err) {
        *err = "Alembic support not built into this Natron binary.";
    }
    return false;
#endif
}

// ---------------------------------------------------------------------------
// glTF / FBX loading through the shared archive runtime
// ---------------------------------------------------------------------------

namespace {

// Append `src` to `dst`, baking the entry's world matrix `world` into the
// appended vertices (identity for skinned glTF entries — their deformed
// vertices are already in world space) and re-basing vertex indices. UVs are
// per face-vertex, parallel to faceIndices: parts without UVs contribute
// zero-padded slots so the interleaving stays aligned. `partColor` (when
// non-null) is baked as per face-corner colors — a merged multi-material
// asset keeps each part's file material color on its faces (single MeshData =
// no per-part material slots; consumers shade the face colors). Call
// importBuildEdgeIndices() once after all parts are appended.
void
appendArchiveMesh(const MeshData& src, const float world[16], MeshData* dst,
                  const float partColor[3] = nullptr)
{
    const std::size_t vertexOffset = dst->numVertices;
    const std::size_t faceIdxBegin = dst->faceIndices.size();

    // Vertices: copy, then bake `world` over the appended slice only.
    dst->vertices.reserve(dst->vertices.size() + src.vertices.size());
    dst->vertices.insert(dst->vertices.end(), src.vertices.begin(), src.vertices.end());
    if (world) {
        const std::size_t end = dst->vertices.size();
        for (std::size_t i = vertexOffset * 3; i + 2 < end; i += 3) {
            const float x = dst->vertices[i];
            const float y = dst->vertices[i + 1];
            const float z = dst->vertices[i + 2];
            dst->vertices[i]     = world[0]  * x + world[4]  * y + world[8]  * z + world[12];
            dst->vertices[i + 1] = world[1]  * x + world[5]  * y + world[9]  * z + world[13];
            dst->vertices[i + 2] = world[2]  * x + world[6]  * y + world[10] * z + world[14];
        }
    }
    dst->numVertices += src.numVertices;

    for (std::size_t i = 0; i < src.faceIndices.size(); ++i) {
        dst->faceIndices.push_back(src.faceIndices[i] + (int)vertexOffset);
    }
    dst->faceCounts.insert(dst->faceCounts.end(),
                           src.faceCounts.begin(), src.faceCounts.end());
    dst->numFaces += src.faceCounts.size();

    if (partColor) {
        dst->vertexColors.resize(faceIdxBegin * 3, 0.0f);
        for (std::size_t i = 0; i < src.faceIndices.size(); ++i) {
            dst->vertexColors.push_back(partColor[0]);
            dst->vertexColors.push_back(partColor[1]);
            dst->vertexColors.push_back(partColor[2]);
        }
        dst->hasVertexColors = true;
        dst->vertexColorsAreMaterial = true;
    }

    const bool srcUVs = src.hasUVs && src.texCoordComponents == 2;
    if (srcUVs) {
        dst->hasUVs = true;
        dst->texCoordComponents = 2;
    }
    if (dst->hasUVs && dst->texCoordComponents == 2) {
        // Zero-pad any earlier parts that had no UVs so the slots stay aligned.
        dst->uvs.resize(faceIdxBegin * 2, 0.0f);
        if (srcUVs) {
            dst->uvs.insert(dst->uvs.end(), src.uvs.begin(), src.uvs.end());
        } else {
            dst->uvs.resize(faceIdxBegin * 2 + src.faceIndices.size() * 2, 0.0f);
        }
    }
}

// Core of ReadGeo::buildSceneMesh: build the merged / single-part mesh from
// an ALREADY-EVALUATED frame state. Shared verbatim by the single-file path
// (the node's own runtime + built cache) and the file-sequence path (a
// throwaway per-frame GeoArchiveRuntime evaluated at key 0). Caller provides
// the frame state; the caller is responsible for any cache insert.
MeshDataPtr
geoBuildSceneMeshCore(const GeoArchiveRuntime& rt,
                      const std::shared_ptr<const GeoArchiveFrameEval>& st,
                      const std::vector<int>& meshEntries,
                      const std::string& chosenLabel,
                      int chosenIdx,
                      bool bake,
                      double fps, double timeEff, int key,
                      std::vector<int>* outUsedMaterialIdxs = nullptr,
                      const std::function<bool(double)>* progress = nullptr)
{
    const GeoArchiveResult& data = rt.data;
    MeshDataPtr mesh(new MeshData);
    // Per-face material slots (merged builds): distinct file-material indices
    // in first-use order — the stored face value is position+1 (0 = no file
    // material). outUsedMaterialIdxs hands the table back to buildSceneMesh
    // for getMergedMaterialProvider's index space.
    std::vector<int> usedMats;

    if (chosenIdx == 0) {
        // Merged: every mesh entry's evaluated vertices baked through its
        // world matrix, concatenated — the whole asset as one mesh. Each
        // part's file material color bakes onto its face corners (the merged
        // mesh has no per-part material slots; multi-material files keep
        // their per-part colors as face colors).
        // Bake those face colors only when the build actually spans several
        // distinct file materials — that is the case they exist for (per-part
        // color survives the merge). A single-material file's color already
        // reaches the shader through the node-level knob mirror; baking it
        // into the faces as well made the Cycles fallback shader apply the
        // same color twice (base 0.604 x baked 0.604 — bugset #5's
        // single-vs-multi brightness gap on AnimatedMorphCube.glb).
        // Native instancers: flatten every instance into the merged mesh.
        // Prototype meshes already carry their prototype-subtree transform
        // baked in; each instance contributes a copy placed by
        // instancerWorld * instanceTransform. Without this, single-mesh mode
        // on a PointInstancer scene found zero mesh ENTRIES and errored with
        // "no triangle geometry found" even though the file has geometry.
        struct InstDraw {
            int meshIndex;
            float world[16];
        };
        std::vector<InstDraw> instDraws;
        for (std::size_t n = 0; n < data.nodes.size(); ++n) {
            const GeoArchiveNodeData& nd = data.nodes[n];
            if (!nd.isInstancer || nd.instancerIndex < 0 ||
                nd.instancerIndex >= (int)data.instancers.size()) {
                continue;
            }
            const GeoArchiveInstancerData& inst =
                data.instancers[nd.instancerIndex];
            float iw[16];
            rt.worldMatrixAt((int)n, timeEff, fps, 0, iw);
            for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
                const GeoArchiveInstancerPrototype& proto = inst.prototypes[pi];
                const std::size_t nInst = proto.restTransforms.size() / 16;
                for (std::size_t t = 0; t < nInst; ++t) {
                    float w[16];
                    geoArchiveMatMul(iw, &proto.restTransforms[t * 16], w);
                    for (std::size_t k = 0; k < proto.meshIndices.size(); ++k) {
                        const int mi = proto.meshIndices[k];
                        if (mi < 0 || mi >= (int)st->deformed.size() ||
                            !st->deformed[mi]) {
                            continue;
                        }
                        InstDraw d;
                        d.meshIndex = mi;
                        std::memcpy(d.world, w, sizeof(w));
                        instDraws.push_back(d);
                    }
                }
            }
        }

        std::vector<int> distinctMats;
        for (std::size_t e = 0; e < meshEntries.size(); ++e) {
            const int nodeIdx = meshEntries[e];
            if (nodeIdx >= (int)data.nodes.size()) continue;
            const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
            if (nd.meshIndex < 0 || nd.meshIndex >= (int)data.meshes.size()) continue;
            const int mi = data.meshes[nd.meshIndex].materialIndex;
            if (mi < 0 || mi >= (int)data.materials.size() ||
                !data.materials[mi].present) {
                continue;
            }
            bool seen = false;
            for (std::size_t j = 0; j < distinctMats.size(); ++j) {
                if (distinctMats[j] == mi) { seen = true; break; }
            }
            if (!seen) distinctMats.push_back(mi);
        }
        for (std::size_t d = 0; d < instDraws.size(); ++d) {
            const int mi = data.meshes[instDraws[d].meshIndex].materialIndex;
            if (mi < 0 || mi >= (int)data.materials.size() ||
                !data.materials[mi].present) {
                continue;
            }
            bool seen = false;
            for (std::size_t j = 0; j < distinctMats.size(); ++j) {
                if (distinctMats[j] == mi) { seen = true; break; }
            }
            if (!seen) distinctMats.push_back(mi);
        }
        // Any file material present: bake its base color as face colors (the
        // multi-emit viewport serves the same color per entry — with the old
        // ">1 distinct materials" rule, single-material files showed grey in
        // the viewport while multi-emit showed the material color).
        const bool bakeFaceColors = distinctMats.size() >= 1;

        // Pre-reserve the merged buffers once. appendArchiveMesh's per-part
        // reserve used to request exactly (already appended + this part),
        // forcing a full reallocation+copy of the entire accumulated mesh on
        // every part -- O(parts^2) for large USD scenes (the Pavillon
        // Barcelone 20k-mesh hang). Sum all source sizes first; the appends
        // then run without reallocation.
        std::size_t totalVertexFloats = 0;
        std::size_t totalFaceIndices = 0;
        std::size_t totalFaceCounts = 0;
        bool anyUVs = false;
        for (std::size_t e = 0; e < meshEntries.size(); ++e) {
            const int nodeIdx = meshEntries[e];
            if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) continue;
            const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
            if (nd.meshIndex < 0 || nd.meshIndex >= (int)st->deformed.size() ||
                !st->deformed[nd.meshIndex]) {
                continue;
            }
            const MeshData& src = *st->deformed[nd.meshIndex];
            totalVertexFloats += src.vertices.size();
            totalFaceIndices += src.faceIndices.size();
            totalFaceCounts += src.faceCounts.size();
            if (src.hasUVs && src.texCoordComponents == 2) anyUVs = true;
        }
        for (std::size_t d = 0; d < instDraws.size(); ++d) {
            const MeshData& src = *st->deformed[instDraws[d].meshIndex];
            totalVertexFloats += src.vertices.size();
            totalFaceIndices += src.faceIndices.size();
            totalFaceCounts += src.faceCounts.size();
            if (src.hasUVs && src.texCoordComponents == 2) anyUVs = true;
        }
        mesh->vertices.reserve(totalVertexFloats);
        mesh->faceIndices.reserve(totalFaceIndices);
        mesh->faceCounts.reserve(totalFaceCounts);
        mesh->faceMaterials.reserve(totalFaceCounts);
        if (anyUVs) mesh->uvs.reserve(totalFaceIndices * 2);
        if (bakeFaceColors) mesh->vertexColors.reserve(totalFaceIndices * 3);

        // Append one evaluated source mesh through `world`, baking its file
        // material colour onto face corners (when enabled) and recording its
        // per-face material slot. Shared by mesh entries and instanced copies.
        auto appendPart = [&](const MeshData& src, const float world[16],
                              int materialIndex) {
            float partColor[3] = { -1.f, 0.f, 0.f };
            if (bakeFaceColors && materialIndex >= 0 &&
                materialIndex < (int)data.materials.size() &&
                data.materials[materialIndex].present) {
                const GeoImportMaterial& m = data.materials[materialIndex];
                partColor[0] = (float)m.baseColor[0];
                partColor[1] = (float)m.baseColor[1];
                partColor[2] = (float)m.baseColor[2];
            }
            // Per-face material trace: the merged mesh may span several file
            // materials - record each face's compressed slot (position+1 in
            // usedMats, 0 = no material) so Cycles binds one shader per
            // slot. Faces of parts with no file material get 0.
            const std::size_t faceStart = mesh->faceCounts.size();
            appendArchiveMesh(src, world, mesh.get(),
                              partColor[0] >= 0.f ? partColor : nullptr);
            const std::size_t faceEnd = mesh->faceCounts.size();
            if (faceEnd > faceStart) {
                mesh->faceMaterials.resize(faceEnd, 0);
                int slot = 0;
                bool found = false;
                if (materialIndex >= 0 &&
                    materialIndex < (int)data.materials.size() &&
                    data.materials[materialIndex].present) {
                    for (std::size_t j = 0; j < usedMats.size(); ++j) {
                        if (usedMats[j] == materialIndex) {
                            slot = (int)j + 1;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        usedMats.push_back(materialIndex);
                        slot = (int)usedMats.size();
                    }
                }
                for (std::size_t f = faceStart; f < faceEnd; ++f) {
                    mesh->faceMaterials[f] = slot;
                }
            }
        };

        for (std::size_t e = 0; e < meshEntries.size(); ++e) {
            // Heavy merged builds report progress/cancel here. The callback is
            // only supplied by loadSceneGeo on the GUI thread; render/frame
            // builds pass nullptr. Unlock/processEvents/relock happens inside
            // the callback so the viewport cannot deadlock on _meshMutex.
            if (progress && (e % 128u) == 0) {
                const double f = totalFaceCounts > 0
                                     ? (double)mesh->faceCounts.size() / (double)totalFaceCounts
                                     : 1.0;
                if (!(*progress)(f)) {
                    return MeshDataPtr();
                }
            }
            const int nodeIdx = meshEntries[e];
            if (nodeIdx >= (int)data.nodes.size()) continue;
            const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
            if (nd.meshIndex < 0 || nd.meshIndex >= (int)st->deformed.size() ||
                !st->deformed[nd.meshIndex]) {
                continue;
            }
            const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
            float world[16];
            rt.worldMatrixAt(nodeIdx, timeEff, fps, 0, world);
            if (std::getenv("NATRON_DEBUG_GEOIO")) {
                std::fprintf(stderr,
                             "[GEOIO] merged part %d node %d worldDiag=(%.4f,%.4f,%.4f) tr=(%.4f,%.4f,%.4f)\n",
                             (int)e, nodeIdx, world[0], world[5], world[10],
                             world[12], world[13], world[14]);
                const MeshData& srcM = *st->deformed[nd.meshIndex];
                if (srcM.vertices.size() >= 3) {
                    std::fprintf(stderr,
                                 "[GEOIO]   src v0=(%.4f,%.4f,%.4f) srcNumVerts=%d"
                                 " srcCorners=%d srcUvSlots=%d srcHasUv=%d srcTcc=%d"
                                 " dstCornersBefore=%d dstUvSlotsBefore=%d\n",
                                 srcM.vertices[0], srcM.vertices[1],
                                 srcM.vertices[2], (int)srcM.numVertices,
                                 (int)srcM.faceIndices.size(),
                                 (int)(srcM.uvs.size() / 2),
                                 srcM.hasUVs ? 1 : 0,
                                 srcM.texCoordComponents,
                                 (int)mesh->faceIndices.size(),
                                 (int)(mesh->uvs.size() / 2));
                }
            }
            appendPart(*st->deformed[nd.meshIndex], world, md.materialIndex);
            if (std::getenv("NATRON_DEBUG_GEOIO") && mesh->vertices.size() >= 3) {
                std::fprintf(stderr,
                             "[GEOIO]   baked v0=(%.4f,%.4f,%.4f)\n",
                             mesh->vertices[0], mesh->vertices[1],
                             mesh->vertices[2]);
            }
        }
        // Instanced copies (after the plain mesh entries).
        for (std::size_t d = 0; d < instDraws.size(); ++d) {
            if (progress && (d % 128u) == 0) {
                const double f = totalFaceCounts > 0
                                     ? (double)mesh->faceCounts.size() / (double)totalFaceCounts
                                     : 1.0;
                if (!(*progress)(f)) {
                    return MeshDataPtr();
                }
            }
            const InstDraw& dr = instDraws[d];
            if (dr.meshIndex < 0 || dr.meshIndex >= (int)st->deformed.size() ||
                !st->deformed[dr.meshIndex]) {
                continue;
            }
            appendPart(*st->deformed[dr.meshIndex], dr.world,
                       data.meshes[dr.meshIndex].materialIndex);
        }
    } else if (chosenIdx - 1 < (int)meshEntries.size()) {
        // Single part.
        const int nodeIdx = meshEntries[chosenIdx - 1];
        if (nodeIdx < (int)data.nodes.size()) {
            const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
            MeshDataPtr src;
            if (nd.meshIndex >= 0 && nd.meshIndex < (int)st->deformed.size()) {
                src = st->deformed[nd.meshIndex];
            }
            if (src) {
                // Single part: no face-color bake — the node-level material
                // knobs mirror this part's file material at load, so the
                // color reaches the shader exactly once (a bake here applied
                // the same color a second time through the Cycles face-color
                // multiply).
                const float* pc = nullptr;
                if (bake) {
                    // Baked: the part's evaluated world matrix goes into the
                    // vertices; MeshData::transform stays identity.
                    float world[16];
                    rt.worldMatrixAt(nodeIdx, timeEff, fps, 0, world);
                    appendArchiveMesh(*src, world, mesh.get(), pc);
                } else {
                    // Non-baked: the part keeps its node-local vertices and
                    // the part's world matrix rides in MeshData::transform —
                    // the animation keeps flowing through it and the user
                    // T/R/S composes on top in every consumer.
                    float identity[16];
                    geoArchiveMatIdentity(identity);
                    appendArchiveMesh(*src, identity, mesh.get(), pc);
                    rt.worldMatrixAt(nodeIdx, timeEff, fps, 0, mesh->transform);
                }
            }
        }
    }
    // Edge indices for the viewport wireframe. Skipped for very dense meshes:
    // the array alone is ~2x the corner count (8.9M ints for a 1.5M-triangle
    // scan) and the viewport wire pass would push millions of immediate-mode
    // lines every paint, drowning the shaded fill in a uniform grey — the
    // archive path never builds edges, so big assets shaded clean there while
    // a rebuilt ReadGeo of the same file turned into a grey blob.
    if (mesh->faceIndices.size() <= 4000000) {
        importBuildEdgeIndices(mesh.get());
    }

    // Geometry-loader diagnostics gate (same pattern as NATRON_DEBUG_SC):
    // set env NATRON_DEBUG_GEOIO=1 to dump the raw built geometry (vertex
    // values, not just counts) so headless tests can verify what the loader
    // actually produced — a degenerate all-zero vertex array renders as an
    // empty scene and is invisible in the counts alone.
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::ostringstream dbg;
        dbg << "[GEOIO] fmt="
            << (rt.isFbx ? "FBX" : (rt.isUsd ? "USD" : "glTF"))
            << " frame=" << (key + 1) << " sel=" << chosenLabel
            << " bake=" << (bake ? 1 : 0)
            << " verts=" << mesh->numVertices
            << " faces=" << mesh->numFaces
            << " uvslots=" << (mesh->uvs.size() / 2)
            << " vcolors=" << (mesh->hasVertexColors ? (int)(mesh->vertexColors.size() / 3) : -1)
            << " c0..c5=";
        for (std::size_t i = 0; i < mesh->vertexColors.size() && i < 6; ++i) {
            dbg << mesh->vertexColors[i] << ",";
        }
        dbg << " v0..v5=";
        for (std::size_t i = 0; i < mesh->vertices.size() && i < 6; ++i) {
            dbg << mesh->vertices[i] << ",";
        }
        dbg << " faceCounts0..3=";
        for (std::size_t i = 0; i < mesh->faceCounts.size() && i < 4; ++i) {
            dbg << mesh->faceCounts[i] << ",";
        }
        dbg << " faceIdx0..5=";
        for (std::size_t i = 0; i < mesh->faceIndices.size() && i < 6; ++i) {
            dbg << mesh->faceIndices[i] << ",";
        }
        dbg << " uv0..u11=";
        for (std::size_t i = 0; i < mesh->uvs.size() && i < 12; ++i) {
            dbg << mesh->uvs[i] << ",";
        }
        if (mesh->uvs.size()) {
            float umn = mesh->uvs[0], umx = umn, vmn = mesh->uvs[1], vmx = vmn;
            for (std::size_t i = 0; i + 1 < mesh->uvs.size(); i += 2) {
                umn = std::min(umn, mesh->uvs[i]);
                umx = std::max(umx, mesh->uvs[i]);
                vmn = std::min(vmn, mesh->uvs[i + 1]);
                vmx = std::max(vmx, mesh->uvs[i + 1]);
            }
            dbg << " uvr=[u" << umn << ".." << umx << " v" << vmn << ".." << vmx << "]";
        }
        dbg << " tr=";
        for (int i = 0; i < 16; ++i) {
            dbg << mesh->transform[i] << ",";
        }
        // Vertex bbox: direct deformation evidence (morph weights move the
        // bbox even when v0..v5 happen to be unmoved corners).
        if (!mesh->vertices.empty()) {
            float bmn[3] = { mesh->vertices[0], mesh->vertices[1], mesh->vertices[2] };
            float bmx[3] = { bmn[0], bmn[1], bmn[2] };
            for (std::size_t i = 0; i + 2 < mesh->vertices.size(); i += 3) {
                for (int a = 0; a < 3; ++a) {
                    bmn[a] = std::min(bmn[a], mesh->vertices[i + a]);
                    bmx[a] = std::max(bmx[a], mesh->vertices[i + a]);
                }
            }
            dbg << " bbox=[" << bmn[0] << "," << bmn[1] << "," << bmn[2]
                << " .. " << bmx[0] << "," << bmx[1] << "," << bmx[2] << "]";
        }
        fprintf(stderr, "%s\n", dbg.str().c_str());
    }

    if (outUsedMaterialIdxs) {
        *outUsedMaterialIdxs = usedMats;
    }
    return mesh;
}

} // anon

void
ReadGeo::loadSceneGeo(const std::string& path, const std::function<bool(double)>* progress)
{
    // Caller (loadGeoFromFile) holds _meshMutex and the isLoading guard.

    // Label by the file's actual container: .glb vs .gltf (XML/JSON) vs .fbx.
    // (_stricmp is MSVC/MinGW-only; lower-case the extension so Linux builds too.)
    const std::size_t dot = path.find_last_of('.');
    std::string ext = (dot != std::string::npos) ? path.substr(dot) : std::string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    const bool isFbx = (ext == ".fbx");
    const bool isGlb = (ext == ".glb");
    const bool isUsd = (ext == ".usd" || ext == ".usda" || ext == ".usdc" ||
                        ext == ".usdz");
    const char* fmtName = isFbx ? "FBX"
                             : isUsd ? "USD"
                             : (isGlb ? "GLB" : "glTF");

    // Reset the scene-format state: the runtime re-parses from scratch and
    // the built-mesh cache is invalidated with it (freezes/bakes/selections
    // all re-evaluate from the new file).
    _imp->sceneLoaded = false;
    _imp->meshEntries.clear();
    _imp->partLabels.clear();
    _imp->builtCache.clear();
    _imp->mergedMaterialList.clear();
    _imp->mergedMaterialAdapters.clear();
    _imp->rt.clear();

    const bool reverse = _imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue();

    // USD parse (helper process + neutral archive) can be the long pole on
    // large assemblies; give it the pumping/cancellable progress bridge.
    AppInstancePtr parseApp = getApp();
    NodePtr parseNode = getNode();
    const bool showParseProgress = progress && isUsd && parseApp && parseNode &&
                                   !parseApp->isBackground();
    if (showParseProgress) {
        parseApp->progressStart(parseNode,
            tr("Loading geometry...").toStdString(), "readgeo_load", true);
    }

    std::string err;
    if (!_imp->rt.loadFile(path, reverse, err, progress)) {
        if (err == "cancelled") {
            setPersistentMessage(eMessageTypeWarning,
                tr("Loading canceled.").toStdString());
        } else {
            setPersistentMessage(eMessageTypeError, err);
        }
        if (showParseProgress) parseApp->progressEnd(parseNode);
        return;
    }
    if (showParseProgress) {
        (*progress)(0.5);
        parseApp->progressEnd(parseNode);
    }
    // Single-mesh mode applies transforms in its own build step (the merged
    // path multiplies worldMatrixAt into the corners; the single-part path
    // bakes or rides MeshData::transform per the Bake Transforms knob). The
    // eval bake post-pass must stay OFF here — a leaked ON flag from a
    // multi-emit load double-applied the root transform (toggle-drift bug).
    _imp->rt.bakeMeshWorld = false;
    const GeoArchiveResult& data = _imp->rt.data;

    // Mesh entries are the renderable parts (glTF primitives / FBX
    // mesh x material); transform-only nodes are skipped.
    for (int i = 0; i < (int)data.nodes.size(); ++i) {
        if (data.nodes[i].isMesh) _imp->meshEntries.push_back(i);
    }
    // Native instancers (USD PointInstancer) have no mesh NODES: their
    // prototype meshes live in meshes[] and are referenced by the instancer.
    // Single-mesh mode flattens every instance in geoBuildSceneMeshCore, so a
    // scene can be non-empty even with zero mesh entries (the city test
    // scene). Count the instance geometry for the heavy-build gate/info.
    std::size_t instancerCount = 0;
    std::size_t instanceTotal = 0;
    std::size_t instVerts = 0;
    std::size_t instFaces = 0;
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        if (!nd.isInstancer || nd.instancerIndex < 0 ||
            nd.instancerIndex >= (int)data.instancers.size()) {
            continue;
        }
        ++instancerCount;
        const GeoArchiveInstancerData& inst = data.instancers[nd.instancerIndex];
        for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
            const GeoArchiveInstancerPrototype& proto = inst.prototypes[pi];
            const std::size_t nInst = proto.restTransforms.size() / 16;
            instanceTotal += nInst;
            for (std::size_t k = 0; k < proto.meshIndices.size(); ++k) {
                const int mi = proto.meshIndices[k];
                if (mi < 0 || mi >= (int)data.meshes.size() ||
                    !data.meshes[mi].mesh) {
                    continue;
                }
                instVerts += (std::size_t)data.meshes[mi].mesh->numVertices * nInst;
                instFaces += (std::size_t)data.meshes[mi].mesh->numFaces * nInst;
            }
        }
    }
    if (_imp->meshEntries.empty() && instancerCount == 0) {
        setPersistentMessage(eMessageTypeError,
            std::string(fmtName) + ": no triangle geometry found in the file");
        return;
    }

    // Gate for the cancellable merged build. File size is not a predictor
    // (classroom is 21 MB with 0.6M faces; the Pavillon is 10 MB with 45.7M
    // faces), so decide from the parsed mesh payload after the cheap parse.
    // Classroom: 798 meshes / 0.6M verts+faces -> normal synchronous load.
    // Pavillon: 20,726 meshes / 49M verts / 45.7M faces -> progress + cancel.
    std::size_t totalVerts = 0;
    std::size_t totalFaces = 0;
    for (std::size_t i = 0; i < _imp->meshEntries.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[_imp->meshEntries[i]];
        if (nd.meshIndex < 0 || nd.meshIndex >= (int)data.meshes.size()) {
            continue;
        }
        const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
        if (!md.mesh) {
            continue;
        }
        totalVerts += md.mesh->numVertices;
        totalFaces += md.mesh->numFaces;
    }
    totalVerts += instVerts;
    totalFaces += instFaces;
    const bool heavyMerged = _imp->meshEntries.size() >= 4000 ||
                             totalVerts >= 4000000 ||
                             totalFaces >= 4000000;

    // Object dropdown: entry 0 is the merged asset, then one entry per part
    // (scene paths like "/Car/Body").
    _imp->partLabels.push_back(std::string("All parts (merged)"));
    for (std::size_t i = 0; i < _imp->meshEntries.size(); ++i) {
        _imp->partLabels.push_back(data.nodes[_imp->meshEntries[i]].fullPath);
    }
    KnobChoicePtr objKnob = _imp->objectPath.lock();
    int chosenIdx = 0;
    if (objKnob) {
        std::vector<ChoiceOption> entries;
        for (std::size_t i = 0; i < _imp->partLabels.size(); ++i) {
            entries.push_back(ChoiceOption(_imp->partLabels[i], "", ""));
        }
        objKnob->populateChoices(entries);
        chosenIdx = objKnob->getValue();
        if (chosenIdx < 0 || (std::size_t)chosenIdx >= _imp->partLabels.size()) {
            chosenIdx = 0;
            objKnob->setValue(0);
        }
    }

    AppInstancePtr progressApp = getApp();
    NodePtr progressNode = getNode();
    const bool showProgress = heavyMerged && chosenIdx == 0 &&
                              progress != nullptr && progressApp && progressNode &&
                              !progressApp->isBackground();

    struct LoadProgressGuard {
        AppInstancePtr app;
        NodePtr node;
        bool active;
        LoadProgressGuard(const AppInstancePtr& a, const NodePtr& n, bool on)
            : app(a), node(n), active(on) {}
        ~LoadProgressGuard() {
            if (active && app && node) {
                app->progressEnd(node);
            }
        }
    };
    LoadProgressGuard progressGuard(progressApp, progressNode, showProgress);

    std::function<bool(double)> mergeProgress;
    if (showProgress) {
        progressApp->progressStart(progressNode,
            tr("Loading geometry...").toStdString(), "readgeo_load", true);
        if (!(*progress)(0.0)) {
            setPersistentMessage(eMessageTypeWarning, "Loading geometry canceled.");
            return;
        }
        mergeProgress = [progress](double t) -> bool {
            return (*progress)(0.05 + 0.95 * t);
        };
    }

    // Publish the initial mesh (frame 1). Per-frame fetches go through
    // getMeshData -> buildSceneMesh from here on.
    MeshDataPtr mesh = buildSceneMesh(1.0, showProgress ? &mergeProgress : nullptr);
    if (!mesh) {
        if (showProgress) {
            setPersistentMessage(eMessageTypeWarning, "Loading geometry canceled.");
        }
        return;
    }
    if (showProgress) {
        (*progress)(1.0);
    }
    _imp->sceneLoaded = true;

    // Animated archive: if the project frame range is still the untouched
    // default, fit it to the animation length so the play button actually
    // plays the clip instead of looping a static tail.
    if (_imp->rt.hasAnimation && getApp() && getApp()->getProject()) {
        const double fps = archiveFps();
        const double dur = _imp->rt.animTimeEnd - _imp->rt.animTimeBegin;
        if (dur > 0.0 && fps > 0.0) {
            const int nFrames = (int)std::lround(dur * fps) + 1;
            if (nFrames > 1) {
                getApp()->getProject()->unionFrameRangeWith(1, nFrames);
            }
        }
    }

    // Material: the selected part's (single mode), else the first part that
    // carries one in the file. A FILE SWAP to a material-less file must NOT
    // inherit the previous file's material/texture (the knob mirror is the
    // Cycles single-mode material): reset to defaults then — reloading the
    // SAME file keeps the user's manual settings.
    const bool replacingFile = _imp->loadedFilePath.empty()
                                   ? false
                                   : (_imp->loadedFilePath != path);
    const GeoImportMaterial* mat = NULL;
    if (chosenIdx > 0) {
        const GeoArchiveNodeData& nd = data.nodes[_imp->meshEntries[chosenIdx - 1]];
        const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
        if (md.materialIndex >= 0 && md.materialIndex < (int)data.materials.size() &&
            data.materials[md.materialIndex].present) {
            mat = &data.materials[md.materialIndex];
        }
    } else {
        for (std::size_t i = 0; i < _imp->meshEntries.size() && !mat; ++i) {
            const GeoArchiveNodeData& nd = data.nodes[_imp->meshEntries[i]];
            const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
            if (md.materialIndex >= 0 && md.materialIndex < (int)data.materials.size() &&
                data.materials[md.materialIndex].present) {
                mat = &data.materials[md.materialIndex];
            }
        }
        // Instancer-only scene: seed the knob mirror from the first
        // prototype material the same way.
        for (std::size_t i = 0; i < data.instancers.size() && !mat; ++i) {
            const GeoArchiveInstancerData& inst = data.instancers[i];
            for (std::size_t pi = 0; pi < inst.prototypes.size() && !mat; ++pi) {
                const GeoArchiveInstancerPrototype& proto = inst.prototypes[pi];
                for (std::size_t k = 0; k < proto.meshIndices.size() && !mat; ++k) {
                    const int mi = proto.meshIndices[k];
                    if (mi < 0 || mi >= (int)data.meshes.size()) continue;
                    const GeoArchiveMeshData& md = data.meshes[mi];
                    if (md.materialIndex >= 0 &&
                        md.materialIndex < (int)data.materials.size() &&
                        data.materials[md.materialIndex].present) {
                        mat = &data.materials[md.materialIndex];
                    }
                }
            }
        }
    }
    if (mat && (replacingFile || materialKnobsAtDefaults() || materialKnobsMatchFile(*mat))) {
        // Seed the knob mirror from the file when the file changed, when the
        // knobs have never been written (fresh instance — loadedFilePath is
        // still empty here, so replacingFile alone misses the FIRST load and
        // the mirror stayed at factory values), or when the knobs are still
        // in sync with it (project open: the serialized mirror). A same-file
        // reload after the user dragged Roughness / Specular / ... must KEEP
        // their edits — re-seeding snapped the sliders back to the loaded
        // values on every Reload / mode flip / Object change / project open.
        applyImportedMaterialKnobs(*mat);
    } else if (!mat && replacingFile) {
        resetMaterialKnobs();
    }

    _imp->loadedFilePath = path;
    _imp->loadedObjectPath = _imp->partLabels[chosenIdx];

    // Compact single line, same style as ReadGeoArchive's info.
    std::ostringstream ss;
    ss << _imp->meshEntries.size() << " parts, "
       << (mesh ? mesh->numVertices : 0) << " verts, "
       << (mesh ? mesh->numFaces : 0) << " faces";
    if (instancerCount > 0) {
        ss << " | " << instancerCount << " instancer"
           << (instancerCount > 1 ? "s" : "") << ", "
           << instanceTotal << " instances";
    }
    if (_imp->rt.isFbx) {
        ss << " | FBX";
    } else if (_imp->rt.isUsd) {
        ss << " | USD";
    } else {
        ss << " | glTF";
    }
    if (mesh && mesh->hasUVs) {
        ss << " | UVs";
    }
    // Morph targets (shape keys): count targets over DISTINCT morph sets —
    // the material pieces of one FBX node mesh share one set.
    {
        std::set<const GeoMorphSet*> seen;
        std::size_t numMorphs = 0;
        for (std::size_t i = 0; i < _imp->meshEntries.size(); ++i) {
            const GeoArchiveMeshData& md = data.meshes[data.nodes[_imp->meshEntries[i]].meshIndex];
            if (md.morphs && seen.insert(md.morphs.get()).second) {
                numMorphs += md.morphs->targets.size();
            }
        }
        if (numMorphs > 0) {
            ss << " | " << numMorphs << " morphs";
        }
    }
    if (_imp->rt.hasAnimation) {
        ss << " | anim";
        if (_imp->freezeAtFrame.lock() && _imp->freezeAtFrame.lock()->getValue()) {
            ss << " (frozen@" << (_imp->freezeFrame.lock() ? _imp->freezeFrame.lock()->getValue() : 1) << ")";
        }
    }
    if (!mat) {
        ss << " | no material";
    }
    _imp->info.lock()->setValue(ss.str());

    // Morph Weight knobs: sync to the file's distinct morph sets (no-op when
    // the file has none — the knobs drop). Caller (loadGeoFromFile) holds
    // _meshMutex; the panel refresh inside recreateKnobs never re-enters it,
    // so the call can run under the lock.
    {
        std::vector<GeoMorphTargetRef> targets;
        collectMorphTargets(&targets);
        if (syncMorphWeightKnobs(targets)) {
            recreateKnobs(true);
        }
    }

    clearPersistentMessage(false);
}

MeshDataPtr
ReadGeo::buildSceneMesh(double time, const std::function<bool(double)>* progress) const
{
    // Caller holds _meshMutex (getMeshData / loadGeoFromFile serialise on it,
    // which also guards the archive data and the built-mesh cache below).
    ReadGeoPrivate* imp = _imp.get();

    // Frozen evaluation: frame N maps to source key N-1 (frame 1 = key 0).
    const bool frozen = imp->freezeAtFrame.lock() && imp->freezeAtFrame.lock()->getValue();
    const int frozenFrame = imp->freezeFrame.lock() ? imp->freezeFrame.lock()->getValue() : 1;
    int key;
    if (frozen) {
        key = frozenFrame > 1 ? frozenFrame - 1 : 0;
    } else {
        const double f = time - 1.0;
        key = (int)std::floor(f);
        if (key < 0) key = 0;
    }

    const KnobChoicePtr objKnob = imp->objectPath.lock();
    int chosenIdx = objKnob ? objKnob->getValue() : 0;
    if (chosenIdx < 0 || (std::size_t)chosenIdx >= imp->partLabels.size()) {
        chosenIdx = 0;
    }

    const bool bake = imp->bakeTransforms.lock() && imp->bakeTransforms.lock()->getValue();

    // Frame-invariant files (no animated channels, not a sequence) produce the
    // same merged geometry on every frame: cache one build and let frame
    // changes reuse it (MooreLane: 10M verts would otherwise rebuild per frame).
    const bool frameInvariant = (!imp->rt.hasAnimation && !imp->seq.isSequence);
    const int evalKey = frameInvariant ? 0 : key;

    const std::tuple<int, int, bool> cacheKey(evalKey, chosenIdx, bake);
    {
        std::map<std::tuple<int, int, bool>, MeshDataPtr>::const_iterator it =
            imp->builtCache.find(cacheKey);
        if (it != imp->builtCache.end()) return it->second;
    }

    const double fps = getApp() ? getApp()->getProjectFrameRate() : 24.0;
    // Non-frozen sub-frame time (motion blur) lerps rigid transforms via
    // worldMatrixAt; the frozen evaluation maps to the exact frame.
    const double timeEff = frameInvariant ? 1.0
                         : (frozen ? (double)(key + 1) : time);

    // Morph-weight override: fill the runtime store from the user's weight
    // knobs at the frame time the key maps to (matching the frame-cache
    // granularity — the same snap the file's animated weights get through
    // ensureFrameState). Must run before ensureFrameState: the evaluators
    // read the store. Caller holds _meshMutex.
    applyMorphOverrideAt((double)(evalKey + 1));

    const std::chrono::steady_clock::time_point bst0 =
        std::chrono::steady_clock::now();
    const std::shared_ptr<const GeoArchiveFrameEval> st = imp->rt.ensureFrameState(fps, evalKey);
    const std::chrono::steady_clock::time_point bst1 =
        std::chrono::steady_clock::now();

    const std::string chosenLabel =
        (chosenIdx >= 0 && chosenIdx < (int)imp->partLabels.size())
            ? imp->partLabels[chosenIdx] : std::string();
    std::vector<int> usedMats;
    MeshDataPtr mesh = geoBuildSceneMeshCore(imp->rt, st, imp->meshEntries, chosenLabel,
                                             chosenIdx, bake, fps, timeEff, evalKey, &usedMats,
                                             progress);
    if (const char* tf = std::getenv("NATRON_GEOIO_TIMING")) {
        const std::chrono::steady_clock::time_point bst2 =
            std::chrono::steady_clock::now();
        const double ev = std::chrono::duration<double, std::milli>(bst1 - bst0).count();
        const double mg = std::chrono::duration<double, std::milli>(bst2 - bst1).count();
        FILE* fp = std::fopen(tf, "a");
        if (fp) {
            std::fprintf(fp, "[BST] key=%d eval=%.1fms merge=%.1fms\n",
                         evalKey, ev, mg);
            std::fclose(fp);
        }
    }
    if (!mesh) {
        return MeshDataPtr();
    }

    // Per-face material table (merged builds): the core's distinct file
    // material indices, first-use order — getMergedMaterialProvider's index
    // space (face values on MeshData are position+1). Empty when the file
    // carries no materials or a single part is selected.
    imp->mergedMaterialList.clear();
    imp->mergedMaterialAdapters.clear();
    if (chosenIdx == 0 && mesh) {
        imp->mergedMaterialList = usedMats;
    }

    imp->builtCache.insert(std::make_pair(cacheKey, mesh));
    return mesh;
}

// One glTF/FBX sequence frame: a throwaway runtime parses the frame file and
// evaluates its frame-0 state; the shared scene-builder output is what gets
// cached as the frame's mesh. Materials already rode in with the reference
// load; sequence content strictly wins over the frame's own animated
// channels (only its frame-zero state is evaluated).
MeshDataPtr
ReadGeo::buildSceneSeqFrame(int frame, std::string* err) const
{
    if (!err) {
        return MeshDataPtr();
    }
    std::map<int, std::string>::const_iterator pit = _imp->seq.files.find(frame);
    if (pit == _imp->seq.files.end()) {
        *err = "no file for frame " + std::to_string(frame);
        return MeshDataPtr();
    }

    std::unique_ptr<GeoArchiveRuntime> frt(new GeoArchiveRuntime);
    const bool reverse = _imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue();
    if (!frt->loadFile(pit->second, reverse, *err)) {
        return MeshDataPtr();
    }
    // No eval bake post-pass: this runtime feeds geoBuildSceneMeshCore only,
    // and the merged path applies worldMatrixAt itself (single-part path
    // handles the Bake Transforms knob via MeshData::transform). Enabling the
    // post-pass here double-applied the root transform.
    const bool bake = _imp->bakeTransforms.lock() && _imp->bakeTransforms.lock()->getValue();
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 24.0;
    const std::shared_ptr<const GeoArchiveFrameEval> st = frt->ensureFrameState(fps, 0);

    // Object selection rides the reference file's dropdown index (parts come
    // in the same order across frames; out-of-range indices build what the
    // frame file has).
    KnobChoicePtr objKnob = _imp->objectPath.lock();
    int chosenIdx = objKnob ? objKnob->getValue() : 0;
    if (chosenIdx < 0) {
        chosenIdx = 0;
    }
    const std::string chosenLabel =
        (chosenIdx >= 0 && chosenIdx < (int)_imp->partLabels.size())
            ? _imp->partLabels[chosenIdx] : std::string();
    return geoBuildSceneMeshCore(*frt, st, _imp->meshEntries, chosenLabel,
                                 chosenIdx, bake, fps, 1.0, 0);
}

void
ReadGeo::resetMaterialKnobs()
{
    if (KnobColorPtr c = _imp->baseColor.lock()) {
        c->setValue(0.8, ViewSpec::all(), 0);
        c->setValue(0.8, ViewSpec::all(), 1);
        c->setValue(0.8, ViewSpec::all(), 2);
    }
    if (KnobDoublePtr k = _imp->roughness.lock()) k->setValue(0.5);
    if (KnobDoublePtr k = _imp->metallic.lock()) k->setValue(0.0);
    if (KnobDoublePtr k = _imp->specular.lock()) k->setValue(0.5);
    if (KnobColorPtr c = _imp->emissionColor.lock()) {
        c->setValue(0.0, ViewSpec::all(), 0);
        c->setValue(0.0, ViewSpec::all(), 1);
        c->setValue(0.0, ViewSpec::all(), 2);
    }
    if (KnobDoublePtr k = _imp->emissionStrength.lock()) k->setValue(1.0);
    if (KnobDoublePtr k = _imp->transmission.lock()) k->setValue(0.0);
    if (KnobDoublePtr k = _imp->ior.lock()) k->setValue(1.45);
    // The texture is the one the stale render cannot hide — kill it first so
    // even a partially-applied reset never serves the previous file's image.
    if (KnobFilePtr k = _imp->textureFile.lock()) k->setValue(std::string());
}

// True when the node's material knobs still carry `m`'s values (the knob
// mirror is in sync with the file: a fresh node's defaults, or a just-applied
// mirror). A mismatch means the user has diverged — a same-file reload must
// keep their edits instead of re-seeding from the file.
static bool
approxSameKnob(double a, double b)
{
    return std::fabs(a - b) < 1e-4;
}

bool
ReadGeo::materialKnobsMatchFile(const GeoImportMaterial& m) const
{
    // GUI-time check (no meaningful frame): the reload-reseed rule.
    return materialKnobsMatchFileAt(0.0, m);
}

// True when every mirrored material knob still sits at the resetMaterialKnobs
// factory value (0.8 / 0.5 / 0 / 0.5 / 0 / 1.45 / no texture) — i.e. neither
// the mirror nor the user has written anything into it. A fresh instance
// qualifies; a project-open instance only when the saved knobs were never
// customized.
bool
ReadGeo::materialKnobsAtDefaults() const
{
    if (KnobColorPtr c = _imp->baseColor.lock()) {
        if (!approxSameKnob(c->getValue(0), 0.8) ||
            !approxSameKnob(c->getValue(1), 0.8) ||
            !approxSameKnob(c->getValue(2), 0.8)) {
            return false;
        }
    }
    if (KnobDoublePtr k = _imp->roughness.lock()) {
        if (!approxSameKnob(k->getValue(), 0.5)) return false;
    }
    if (KnobDoublePtr k = _imp->metallic.lock()) {
        if (!approxSameKnob(k->getValue(), 0.0)) return false;
    }
    if (KnobDoublePtr k = _imp->specular.lock()) {
        if (!approxSameKnob(k->getValue(), 0.5)) return false;
    }
    if (KnobDoublePtr k = _imp->transmission.lock()) {
        if (!approxSameKnob(k->getValue(), 0.0)) return false;
    }
    if (KnobDoublePtr k = _imp->ior.lock()) {
        if (!approxSameKnob(k->getValue(), 1.45)) return false;
    }
    if (KnobFilePtr f = _imp->textureFile.lock()) {
        if (!f->getValue().empty()) return false;
    }
    return true;
}

bool
ReadGeo::materialKnobsMatchFileAt(double time, const GeoImportMaterial& m) const
{
    return materialScalarsMatchFileAt(time, m) && materialTextureMatchesFile(m);
}

// Scalar half of materialKnobsMatchFileAt (base color, roughness, metallic,
// specular, transmission, ior) — the merged-slot override keys scalar
// getters off this alone so a texture edit never rides a scalar drag (and
// vice versa).
bool
ReadGeo::materialScalarsMatchFileAt(double time, const GeoImportMaterial& m) const
{
    if (KnobColorPtr c = _imp->baseColor.lock()) {
        if (!approxSameKnob(c->getValueAtTime(time, 0), m.baseColor[0]) ||
            !approxSameKnob(c->getValueAtTime(time, 1), m.baseColor[1]) ||
            !approxSameKnob(c->getValueAtTime(time, 2), m.baseColor[2])) {
            return false;
        }
    }
    if (KnobDoublePtr k = _imp->roughness.lock()) {
        if (!approxSameKnob(k->getValueAtTime(time), m.roughness)) return false;
    }
    if (KnobDoublePtr k = _imp->metallic.lock()) {
        if (!approxSameKnob(k->getValueAtTime(time), m.metallic)) return false;
    }
    if (KnobDoublePtr k = _imp->specular.lock()) {
        if (!approxSameKnob(k->getValueAtTime(time), m.specular)) return false;
    }
    if (KnobDoublePtr k = _imp->transmission.lock()) {
        if (!approxSameKnob(k->getValueAtTime(time), m.transmission)) return false;
    }
    if (KnobDoublePtr k = _imp->ior.lock()) {
        if (!approxSameKnob(k->getValueAtTime(time), m.ior)) return false;
    }
    return true;
}

bool
ReadGeo::materialTextureMatchesFile(const GeoImportMaterial& m) const
{
    if (KnobFilePtr f = _imp->textureFile.lock()) {
        return f->getValue() == m.diffuseMapPath;
    }
    return true;
}

bool
ReadGeo::materialKnobsOverrideActive(double time) const
{
    // Multi-emit contract stays file-faithful (per-entry file materials).
    if (isMultiEmit()) return false;
    // No file material (or a connected Material3D, which replaces the whole
    // slot path in CyclesRenderer): the node provider already serves the
    // knobs everywhere — nothing to override.
    if (hasMaterialInput()) return false;
    const GeoImportMaterial* m = activeFileMaterial();
    if (!m) return false;
    return !materialScalarsMatchFileAt(time, *m);
}

bool
ReadGeo::textureKnobOverrideActive() const
{
    // Node-level diffuse-texture override: fires ONLY when the texture knob
    // itself diverges from the active file material's diffuse map — scalar
    // drags must keep every slot's own texture (the mirror holds just the
    // active part's path; keying this off the scalar divergence painted all
    // slots with it).
    if (isMultiEmit()) return false;
    if (hasMaterialInput()) return false;
    const GeoImportMaterial* m = activeFileMaterial();
    if (!m) return false;
    return !materialTextureMatchesFile(*m);
}

void
ReadGeo::applyImportedMaterialKnobs(const GeoImportMaterial& m)
{
    if (!m.present) return;
    if (KnobColorPtr c = _imp->baseColor.lock()) {
        c->setValue(m.baseColor[0], ViewSpec::all(), 0);
        c->setValue(m.baseColor[1], ViewSpec::all(), 1);
        c->setValue(m.baseColor[2], ViewSpec::all(), 2);
    }
    if (KnobDoublePtr k = _imp->roughness.lock()) k->setValue(m.roughness);
    if (KnobDoublePtr k = _imp->metallic.lock()) k->setValue(m.metallic);
    if (KnobDoublePtr k = _imp->specular.lock()) k->setValue(m.specular);
    if (KnobColorPtr c = _imp->emissionColor.lock()) {
        c->setValue(m.emission[0], ViewSpec::all(), 0);
        c->setValue(m.emission[1], ViewSpec::all(), 1);
        c->setValue(m.emission[2], ViewSpec::all(), 2);
    }
    if (KnobDoublePtr k = _imp->emissionStrength.lock()) k->setValue(m.emissionStrength);
    if (KnobDoublePtr k = _imp->transmission.lock()) k->setValue(m.transmission);
    if (KnobDoublePtr k = _imp->ior.lock()) k->setValue(m.ior);
    // Diffuse map: write the resolved path, including clearing it when the
    // file's material has no texture — knob state must match file state
    // (a stale texture from a previously loaded file is worse than a blank).
    if (KnobFilePtr k = _imp->textureFile.lock()) k->setValue(m.diffuseMapPath);
}

// ---------------------------------------------------------------------------
// Object-hierarchy (multi-emit) mode — ported from ReadGeoArchive.cpp.
// Locking discipline: instead of the archive node's archiveMutex every
// accessor below takes _meshMutex (the same guard the single-mesh path
// uses), so a mode flip (which clears both sides) can never interleave with
// a render-thread walk of the other side's accessors.
// ---------------------------------------------------------------------------

bool
ReadGeo::isMultiEmit() const
{
    KnobBoolPtr k = _imp ? _imp->outputSingleMesh.lock() : KnobBoolPtr();
    // Knob missing (older project): the REMOVED ReadGeoArchive node aliased to
    // this class (same BuildEffect, old plugin ID) was hierarchy-only — its
    // serialized projects never carry outputSingleMesh, so they must load in
    // multi-emit. Plain ReadGeo projects default to single-mesh.
    if (!k) {
        return getPluginID() == PLUGINID_NATRON_READGEOARCHIVE;
    }
    // ON = single mesh (classic); OFF = hierarchy multi-emit.
    return !k->getValue();
}

double
ReadGeo::archiveFps() const
{
    KnobDoublePtr k = _imp->fpsKnob.lock();
    const double fpsKnob = k ? k->getValue() : 0.0;
    return fpsKnob > 0.0 ? fpsKnob : (getApp() ? getApp()->getProjectFrameRate() : 24.0);
}

void
ReadGeo::applyModeVisibility()
{
    if (!_imp) return;
    KnobBoolPtr mode = _imp->outputSingleMesh.lock();
    // ON = single mesh (classic); OFF = multi-emit hierarchy.
    const bool multi = mode ? !mode->getValue() : false;

    // --- Single-mesh-only knobs ---
    if (KnobChoicePtr k = _imp->objectPath.lock()) k->setSecret(multi);
    if (KnobBoolPtr k = _imp->freezeAtFrame.lock()) k->setSecret(multi);
    if (KnobIntPtr k = _imp->freezeFrame.lock()) k->setSecret(multi);
    if (KnobColorPtr k = _imp->baseColor.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->roughness.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->metallic.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->specular.lock()) k->setSecret(multi);
    if (KnobColorPtr k = _imp->emissionColor.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->emissionStrength.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->transmission.lock()) k->setSecret(multi);
    if (KnobDoublePtr k = _imp->ior.lock()) k->setSecret(multi);
    if (KnobFilePtr k = _imp->textureFile.lock()) k->setSecret(multi);
    if (KnobChoicePtr k = _imp->diffuseColorspace.lock()) k->setSecret(multi);

    // --- Object-hierarchy-only knobs ---
    if (KnobButtonPtr k = _imp->rebuildMaterialsBtn.lock()) k->setSecret(!multi);
    if (KnobStringPtr k = _imp->objectFilter.lock()) k->setSecret(!multi);
    if (KnobBoolPtr k = _imp->includeMeshes.lock()) k->setSecret(!multi);
    if (KnobBoolPtr k = _imp->showLocators.lock()) k->setSecret(!multi);
    if (KnobDoublePtr k = _imp->locatorSize.lock()) k->setSecret(!multi);
    if (KnobStringPtr k = _imp->excludedPaths.lock()) k->setSecret(!multi);
    // Mode-parity knobs: shown in BOTH modes — they take effect in
    // single-mesh mode too (showBBox draws the real-bounds box around the
    // merged mesh; rotationPivot pivots the user transform at the content
    // centre like multi-emit; frameOffset shifts the abc sample / sequence
    // frame mapping). Hiding them made the modes behave differently.
    if (KnobBoolPtr k = _imp->showBBox.lock()) k->setSecret(false);
    if (KnobIntPtr k = _imp->frameOffset.lock()) k->setSecret(false);
    if (KnobChoicePtr k = _imp->rotationPivot.lock()) k->setSecret(false);
    if (KnobDoublePtr k = _imp->fpsKnob.lock()) k->setSecret(!multi);
}

void
ReadGeo::loadArchiveGeo(const std::string& path,
                        const std::function<bool(double)>* progress)
{
    // Caller (loadGeoFromFile) holds _meshMutex and the isLoading guard; the
    // multi state was already cleared there.

    if (path.empty()) {
        if (KnobStringPtr infoK = _imp->info.lock()) {
            infoK->setValue(std::string("No file selected."));
        }
        return;
    }

    // Reference file for the parse: the stored value itself, or the
    // sequence's first frame file when the knob holds a '#' pattern
    // (detectGeoSequence already stored the sequence in _imp->seq).
    std::string referencePath = path;
    if (_imp->seq.isSequence) {
        std::map<int, std::string>::const_iterator f0 = _imp->seq.files.begin();
        if (f0 == _imp->seq.files.end()) {
            _imp->seq = GeoSequenceInfo();
        } else {
            referencePath = f0->second;
        }
    }

    const bool reverse = _imp->reverseNormals.lock() &&
                         _imp->reverseNormals.lock()->getValue();

    // Progress bridge: the USD helper can spend seconds composing/serializing
    // a large scene. progress() releases the node mutex and pumps the GUI so
    // the app stays responsive and the load can be cancelled.
    AppInstancePtr progressApp = getApp();
    NodePtr progressNode = getNode();
    const bool showProgress = progress && progressApp && progressNode &&
                              !progressApp->isBackground();
    if (showProgress) {
        progressApp->progressStart(progressNode,
            tr("Loading geometry...").toStdString(), "readgeo_load", true);
    }

    const std::chrono::steady_clock::time_point tArchiveStart =
        std::chrono::steady_clock::now();
    std::string err;
    if (!_imp->rt.loadFile(referencePath, reverse, err, progress)) {
        if (err == "cancelled") {
            setPersistentMessage(eMessageTypeWarning,
                tr("Loading canceled.").toStdString());
        } else {
            setPersistentMessage(eMessageTypeError, err);
        }
        _imp->seq = GeoSequenceInfo();
        _imp->seqRt.clear();
        if (showProgress) progressApp->progressEnd(progressNode);
        return;
    }
    // Multi-emit never bakes: the SceneNodes carry the file hierarchy and
    // every consumer (viewport/Scanline/Cycles) applies the world matrices.
    // Baking here re-transformed the ENTIRE archive on every frame change
    // (e.g. MooreLane: 10.4M vertices per frame -> multi-second UI freeze).
    _imp->rt.bakeMeshWorld = false;
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tArchiveStart;
        std::fprintf(stderr, "[GEOIO] load archive-parse   %.3fs\n", d.count());
    }
    finishArchiveGeo(path);
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tArchiveStart;
        std::fprintf(stderr, "[GEOIO] load archive-finish  %.3fs\n", d.count());
    }
    if (showProgress) {
        (*progress)(1.0);
        progressApp->progressEnd(progressNode);
    }
}

void
ReadGeo::finishArchiveGeo(const std::string& path)
{
    // Caller holds _meshMutex; rt.data is parsed and OK.
    const GeoArchiveResult& data = _imp->rt.data;

    // Apply objectFilter + includeMeshes + excludedPaths with SUBTREE
    // semantics (the ReadGeoArchive rule): an entry is visible only if it
    // passes the filter AND its parent entry is visible — parents come
    // before children in data.nodes, so one pass suffices.
    const std::string pattern = _imp->objectFilter.lock() ?
                                    _imp->objectFilter.lock()->getValue() : std::string();
    const bool includeMeshes = _imp->includeMeshes.lock() ?
                                   _imp->includeMeshes.lock()->getValue() : true;
    const std::string excludedRaw = _imp->excludedPaths.lock() ?
                                        _imp->excludedPaths.lock()->getValue() : std::string();
    std::set<std::string> excluded;
    {
        std::size_t pos = 0;
        while (pos <= excludedRaw.size()) {
            std::size_t nl = excludedRaw.find('\n', pos);
            if (nl == std::string::npos) nl = excludedRaw.size();
            std::string line = excludedRaw.substr(pos, nl - pos);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' ||
                                     line.back() == '\t')) {
                line.pop_back();
            }
            std::size_t lead = 0;
            while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
            if (lead) line.erase(0, lead);
            if (!line.empty()) excluded.insert(line);
            if (nl == excludedRaw.size()) break;
            pos = nl + 1;
        }
    }

    std::vector<char> entryVisible(data.nodes.size(), 0);
    for (int i = 0; i < (int)data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        bool pass = true;
        if (!includeMeshes && nd.isMesh) pass = false;
        if (pass && !rgGlobMatch(pattern, nd.fullPath)) pass = false;
        if (pass && excluded.count(nd.fullPath)) pass = false;
        if (pass && nd.parentIndex >= 0) pass = entryVisible[nd.parentIndex] != 0;
        entryVisible[i] = pass ? 1 : 0;
        if (pass) _imp->visible.push_back(i);
    }

    // Info string — compact single line (label-column display), the
    // ReadGeoArchive format including sequence coverage.
    std::size_t numXforms = 0, numMeshes = 0;
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        if (data.nodes[i].isMesh) ++numMeshes; else ++numXforms;
    }
    std::ostringstream ss;
    ss << data.nodes.size() << " entries (" << numXforms << " xform + " << numMeshes
       << " mesh), " << _imp->visible.size() << " shown";
    if (_imp->rt.isFbx) {
        ss << " | FBX";
    } else if (_imp->rt.isUsd) {
        ss << " | USD";
    }
    {
        std::set<const GeoMorphSet*> seen;
        std::size_t numMorphs = 0;
        for (std::size_t i = 0; i < data.meshes.size(); ++i) {
            const GeoArchiveMeshData& md = data.meshes[i];
            if (md.morphs && seen.insert(md.morphs.get()).second) {
                numMorphs += md.morphs->targets.size();
            }
        }
        if (numMorphs > 0) {
            ss << " | " << numMorphs << " morphs";
        }
    }
    if (_imp->rt.hasAnimation) {
        const double dur = _imp->rt.animTimeEnd - _imp->rt.animTimeBegin;
        if (dur > 0.0) {
            const double fps = archiveFps();
            ss << " | ~" << (int)(dur * fps) << "f anim";
        } else {
            ss << " | anim";
        }
    }
    if (_imp->rt.bakeMeshWorld) {
        ss << " | baked";
    }
    if (_imp->seq.isSequence) {
        // Effective timeline range (renumbered evaluation - first file at
        // frame 1; frameOffset shifts it).
        KnobIntPtr fo = _imp->frameOffset.lock();
        int ef0 = 1, ef1 = 1;
        _imp->seq.evalRange(fo ? fo->getValue() : 0, ef0, ef1);
        ss << " | seq frames " << ef0 << "-" << ef1
           << " (" << _imp->seq.files.size() << " files)";
    }
    if (KnobStringPtr infoK = _imp->info.lock()) {
        infoK->setValue(ss.str());
    }

    _imp->loadedFilePath = path;
    _imp->sceneLoaded = true;

    if (_imp->rt.hasAnimation && getApp() && getApp()->getProject()) {
        const double fps = archiveFps();
        const double dur = _imp->rt.animTimeEnd - _imp->rt.animTimeBegin;
        if (dur > 0.0 && fps > 0.0) {
            const int nFrames = (int)std::lround(dur * fps) + 1;
            if (nFrames > 1) {
                getApp()->getProject()->unionFrameRangeWith(1, nFrames);
            }
        }
    }

    clearPersistentMessage(false);

    // Morph Weight knobs: sync to the file's distinct morph sets (over ALL
    // meshes — collectMorphTargets); recreateKnobs can run under _meshMutex
    // (the loadSceneGeo precedent: the panel refresh does not re-enter it).
    {
        std::vector<GeoMorphTargetRef> targets;
        collectMorphTargets(&targets);
        if (syncMorphWeightKnobs(targets)) {
            recreateKnobs(true);
        }
    }
}

void
ReadGeo::loadObjArchiveGeo(const std::string& path)
{
    // Caller (loadGeoFromFile) holds _meshMutex and the isLoading guard; the
    // multi state was already cleared there.
    if (path.empty()) {
        if (KnobStringPtr infoK = _imp->info.lock()) {
            infoK->setValue(std::string("No file selected."));
        }
        return;
    }

    // Reference file for the parse: the stored value itself, or the
    // sequence's first frame file when the knob holds a '#' pattern (the
    // loadArchiveGeo resolution).
    std::string referencePath = path;
    if (_imp->seq.isSequence) {
        std::map<int, std::string>::const_iterator f0 = _imp->seq.files.begin();
        if (f0 == _imp->seq.files.end()) {
            _imp->seq = GeoSequenceInfo();
        } else {
            referencePath = f0->second;
        }
    }

    std::string err;
    GeoArchiveResult objData;
    if (!parseObjArchiveMulti(referencePath, &objData, &err)) {
        setPersistentMessage(eMessageTypeError, err);
        _imp->seq = GeoSequenceInfo();
        _imp->seqRt.clear();
        return;
    }
    // runtime is cleared (loadGeoFromFile); this parse never animates or
    // carries an FBX scene — assign the flat result straight in.
    _imp->rt.data = objData;
    finishArchiveGeo(path);
}

void
ReadGeo::loadAbcArchiveGeo(const std::string& path)
{
    // Caller (loadGeoFromFile) holds _meshMutex and the isLoading guard; the
    // multi state was already cleared there.
    if (path.empty()) {
        if (KnobStringPtr infoK = _imp->info.lock()) {
            infoK->setValue(std::string("No file selected."));
        }
        return;
    }

    // Reference file for the parse: the stored value itself, or the
    // sequence's first frame file when the knob holds a '#' pattern (the
    // loadArchiveGeo resolution).
    std::string referencePath = path;
    if (_imp->seq.isSequence) {
        std::map<int, std::string>::const_iterator f0 = _imp->seq.files.begin();
        if (f0 == _imp->seq.files.end()) {
            _imp->seq = GeoSequenceInfo();
        } else {
            referencePath = f0->second;
        }
    }

    const bool reverse = _imp->reverseNormals.lock() &&
                         _imp->reverseNormals.lock()->getValue();
    std::string err;
    if (!rgAbcParse(referencePath, reverse, &_imp->abcEntries,
                    &_imp->abcSourceFps, &err)) {
        setPersistentMessage(eMessageTypeError, err);
        _imp->abcEntries.clear();
        _imp->abcVisible.clear();
        _imp->abcSourceFps = 0.0;
        _imp->abcLoaded = false;
        _imp->seq = GeoSequenceInfo();
        _imp->seqRt.clear();
        return;
    }

    // Subtree-filtered visibility (the same rule as finishArchiveGeo / the
    // legacy node: filter glob + excludedPaths + includeMeshes, an entry
    // shows only when its parent entry does).
    const std::string pattern = _imp->objectFilter.lock() ?
                                    _imp->objectFilter.lock()->getValue() : std::string();
    const bool includeMeshes = _imp->includeMeshes.lock() ?
                                   _imp->includeMeshes.lock()->getValue() : true;
    const std::string excludedRaw = _imp->excludedPaths.lock() ?
                                        _imp->excludedPaths.lock()->getValue() : std::string();
    std::set<std::string> excluded;
    {
        std::size_t pos = 0;
        while (pos <= excludedRaw.size()) {
            std::size_t nl = excludedRaw.find('\n', pos);
            if (nl == std::string::npos) nl = excludedRaw.size();
            std::string line = excludedRaw.substr(pos, nl - pos);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' ||
                                     line.back() == '\t')) {
                line.pop_back();
            }
            std::size_t lead = 0;
            while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
            if (lead) line.erase(0, lead);
            if (!line.empty()) excluded.insert(line);
            if (nl == excludedRaw.size()) break;
            pos = nl + 1;
        }
    }
    std::vector<char> entryVisible(_imp->abcEntries.size(), 0);
    for (int i = 0; i < (int)_imp->abcEntries.size(); ++i) {
        const RgAbcEntry& e = _imp->abcEntries[i];
        bool pass = true;
        if (!includeMeshes && e.isMesh) pass = false;
        if (pass && !rgGlobMatch(pattern, e.fullPath)) pass = false;
        if (pass && excluded.count(e.fullPath)) pass = false;
        if (pass && e.parentIndex >= 0) pass = entryVisible[e.parentIndex] != 0;
        entryVisible[i] = pass ? 1 : 0;
        if (pass) _imp->abcVisible.push_back(i);
    }

    // Info string (the legacy node's format; the unified node has no
    // Time-mode knob — it evaluates frame-by-frame natively like mode 0).
    std::size_t numXforms = 0, numMeshes = 0;
    for (std::size_t i = 0; i < _imp->abcEntries.size(); ++i) {
        if (_imp->abcEntries[i].isMesh) ++numMeshes; else ++numXforms;
    }
    std::ostringstream ss;
    ss << "Total entries: " << _imp->abcEntries.size()
       << " (xforms: " << numXforms
       << ", meshes: " << numMeshes << ")"
       << " | Visible after filter: " << _imp->abcVisible.size();
    if (_imp->abcSourceFps > 0.0) {
        ss << " | Source FPS: " << _imp->abcSourceFps;
    }
    if (_imp->seq.isSequence) {
        // Effective timeline range (renumbered evaluation - first file at
        // frame 1; frameOffset shifts it).
        KnobIntPtr fo = _imp->frameOffset.lock();
        int ef0 = 1, ef1 = 1;
        _imp->seq.evalRange(fo ? fo->getValue() : 0, ef0, ef1);
        ss << " | seq frames " << ef0 << "-" << ef1
           << " (" << _imp->seq.files.size() << " files)";
    }
    if (KnobStringPtr infoK = _imp->info.lock()) {
        infoK->setValue(ss.str());
    }

    _imp->loadedFilePath = path;
    _imp->sceneLoaded = true;
    _imp->abcLoaded = true;
    clearPersistentMessage(false);
}

// One file per frame (multi-emit): each timeline frame samples its own
// throwaway parse kept in the bounded LRU (ReadGeoArchive policy — the
// caller holds _meshMutex).
std::shared_ptr<GeoArchiveRuntime>
ReadGeo::ensureSequenceFrameArch(double time, bool* outFallbackToReference) const
{
    *outFallbackToReference = true;
    if (time < 0.0 || _imp->seq.files.empty()) {
        return std::shared_ptr<GeoArchiveRuntime>();
    }
    // Renumbered evaluation (GeoSequenceInfo::evalFrame): the sequence's
    // first file shows at timeline frame 1 — the same start a single animated
    // file gets; frameOffset shifts the mapping (positive = earlier file).
    const int frame = [this](double t) {
        KnobIntPtr fo = _imp->frameOffset.lock();
        return _imp->seq.evalFrame((int)std::floor(t), fo ? fo->getValue() : 0);
    }(time);
    std::shared_ptr<GeoArchiveRuntime> frt = _imp->seqRt.get(frame);
    if (frt) {
        *outFallbackToReference = false;
        return frt;
    }

    std::map<int, std::string>::const_iterator it = _imp->seq.files.find(frame);
    if (it == _imp->seq.files.end()) {
        return std::shared_ptr<GeoArchiveRuntime>();
    }
    frt.reset(new GeoArchiveRuntime);
    const bool reverse = _imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue();
    std::string err;
    if (_imp->seq.extension == ".obj") {
        // OBJ sequence: parse the frame file into the flat group hierarchy
        // (loadObjArchiveMulti's rule) instead of the GeoArchiveRuntime
        // scene-format reader, which rejects .obj.
        if (!parseObjArchiveMulti(it->second, &frt->data, &err)) {
            NodePtr n(getNode());
            if (n) n->setPersistentMessage(eMessageTypeError,
                                           "Sequence frame " + std::to_string(frame) + ": " + err);
            return std::shared_ptr<GeoArchiveRuntime>();
        }
    } else if (!frt->loadFile(it->second, reverse, err)) {
        NodePtr n(getNode());
        if (n) n->setPersistentMessage(eMessageTypeError,
                                       "Sequence frame " + std::to_string(frame) + ": " + err);
        return std::shared_ptr<GeoArchiveRuntime>();
    }
    // Inherit the owning runtime's decision (multi-emit = never bake).
    frt->bakeMeshWorld = _imp->rt.bakeMeshWorld;

    // Hierarchy consistency: the frame file must carry the reference's node
    // layout; a mismatching frame cannot be sampled safely (hold the
    // reference frame's data instead).
    if (frt->data.nodes.size() != _imp->rt.data.nodes.size()) {
        NodePtr n(getNode());
        if (n) n->setPersistentMessage(eMessageTypeError,
                                       "Sequence frame " + std::to_string(frame) +
                                           ": hierarchy mismatch (" +
                                           std::to_string(frt->data.nodes.size()) +
                                           " nodes, reference has " +
                                           std::to_string(_imp->rt.data.nodes.size()) +
                                           ") — holding the reference frame's data.");
        return std::shared_ptr<GeoArchiveRuntime>();
    }

    _imp->seqRt.put(frame, frt);
    *outFallbackToReference = false;
    return frt;
}

// Alembic multi-emit sequence: parse the frame file into its own entry
// engine (per-frame files are standalone); the hierarchy check + LRU + the
// hold-the-reference rule mirror ensureSequenceFrameArch.
std::shared_ptr<RgAbcFrame>
ReadGeo::ensureAbcSequenceFrame(double time, bool* outFallbackToReference) const
{
    *outFallbackToReference = true;
    if (time < 0.0 || _imp->seq.files.empty()) {
        return std::shared_ptr<RgAbcFrame>();
    }
    // Renumbered evaluation (GeoSequenceInfo::evalFrame — first file at
    // timeline frame 1; frameOffset shifts, positive = earlier file).
    const int frame = [this](double t) {
        KnobIntPtr fo = _imp->frameOffset.lock();
        return _imp->seq.evalFrame((int)std::floor(t), fo ? fo->getValue() : 0);
    }(time);
    std::shared_ptr<RgAbcFrame> frt = _imp->abcSeqRt.get(frame);
    if (frt) {
        *outFallbackToReference = false;
        return frt;
    }

    std::map<int, std::string>::const_iterator it = _imp->seq.files.find(frame);
    if (it == _imp->seq.files.end()) {
        return std::shared_ptr<RgAbcFrame>();
    }
    frt.reset(new RgAbcFrame);
    const bool reverse = _imp->reverseNormals.lock() && _imp->reverseNormals.lock()->getValue();
    std::string err;
    if (!rgAbcParse(it->second, reverse, &frt->entries, &frt->sourceFps, &err)) {
        NodePtr n(getNode());
        if (n) n->setPersistentMessage(eMessageTypeError,
                                       "Sequence frame " + std::to_string(frame) + ": " + err);
        return std::shared_ptr<RgAbcFrame>();
    }

    // Hierarchy consistency: the frame file must carry the reference's entry
    // layout (count only — the same rule as the runtime path).
    if (frt->entries.size() != _imp->abcEntries.size()) {
        NodePtr n(getNode());
        if (n) n->setPersistentMessage(eMessageTypeError,
                                       "Sequence frame " + std::to_string(frame) +
                                           ": hierarchy mismatch (" +
                                           std::to_string(frt->entries.size()) +
                                           " entries, reference has " +
                                           std::to_string(_imp->abcEntries.size()) +
                                           ") — holding the reference frame's data.");
        return std::shared_ptr<RgAbcFrame>();
    }

    _imp->abcSeqRt.put(frame, frt);
    *outFallbackToReference = false;
    return frt;
}

// --- ArchiveProvider interface (multi-emit; active when Output Single Mesh
// is OFF). Ported from ReadGeoArchive; the idx space is the VISIBLE entry
// index (the same space SceneNode::archiveEntryIdx stores).

int
ReadGeo::getSceneNodeCount() const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    // Alembic multi-emit: the engine's filtered entry list.
    if (_imp->abcLoaded) {
        return (int)_imp->abcVisible.size();
    }
    return (int)_imp->visible.size();
}

std::vector<ArchiveTreeEntry>
ReadGeo::getEntryTree() const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    // Alembic multi-emit: the engine entries (sampleCount = the xform
    // sample count; meshes report their vertex count).
    if (_imp->abcLoaded) {
        std::vector<ArchiveTreeEntry> out;
        out.reserve(_imp->abcEntries.size());
        for (std::size_t i = 0; i < _imp->abcEntries.size(); ++i) {
            const RgAbcEntry& e = _imp->abcEntries[i];
            ArchiveTreeEntry te;
            te.fullPath = e.fullPath;
            te.name = e.name;
            te.parentLocalIdx = e.parentIndex;
            te.isMesh = e.isMesh;
            te.sampleCount = (int)e.sampleMatrices.size();
            te.numVertices = (e.meshData) ? (int)e.meshData->numVertices : 0;
            out.push_back(te);
        }
        return out;
    }
    const GeoArchiveResult& data = _imp->rt.data;
    std::vector<ArchiveTreeEntry> out;
    out.reserve(data.nodes.size());
    // Instancer data index -> the out[] row index of its owning node, so the
    // synthesized prototype rows can be parented to it.
    std::vector<int> instancerOutIndex(data.instancers.size(), -1);
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        ArchiveTreeEntry te;
        te.fullPath = nd.fullPath;
        te.name = nd.name;
        te.parentLocalIdx = nd.parentIndex;
        te.isMesh = nd.isMesh;
        te.sampleCount = (_imp->seq.isSequence ||
                          nd.chanTr >= 0 || nd.chanRot >= 0 || nd.chanSc >= 0) ? 1 : 0;
        te.numVertices = (nd.isMesh && nd.meshIndex >= 0 &&
                          nd.meshIndex < (int)data.meshes.size() &&
                          data.meshes[nd.meshIndex].mesh)
                             ? (int)data.meshes[nd.meshIndex].mesh->numVertices : 0;
        if (nd.isInstancer && nd.instancerIndex >= 0 &&
            nd.instancerIndex < (int)data.instancers.size()) {
            const GeoArchiveInstancerData& inst = data.instancers[nd.instancerIndex];
            te.isInstancer = true;
            instancerOutIndex[(std::size_t)nd.instancerIndex] = (int)out.size();
            int total = 0;
            for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
                const GeoArchiveInstancerPrototype& p = inst.prototypes[pi];
                total += (p.instanceCount > 0)
                             ? p.instanceCount : (int)(p.restTransforms.size() / 16);
            }
            te.instanceCount = total;
        }
        out.push_back(te);
    }
    // Synthesize rows for native-instancer prototypes. USD PointInstancer
    // prototype meshes have no owning node (the helper emits them only as
    // meshes[] entries referenced by the instancer), so without this the
    // Archive Contents tree shows the instancer node but none of the geometry
    // it draws. One prototype-root row per prototype plus one mesh row per
    // prototype mesh; the mesh rows carry the real USD prim paths so
    // GeoMaterialOverride can target them.
    for (std::size_t ii = 0; ii < data.instancers.size(); ++ii) {
        const GeoArchiveInstancerData& inst = data.instancers[ii];
        const int parent = instancerOutIndex[ii];
        for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
            const GeoArchiveInstancerPrototype& p = inst.prototypes[pi];
            const std::string instPath = inst.fullPath.empty() ? inst.name : inst.fullPath;
            const std::string protoPath = !p.fullPath.empty()
                ? p.fullPath
                : instPath + "/prototype_" + std::to_string((int)pi);
            const std::string protoName = !p.name.empty()
                ? p.name : "prototype_" + std::to_string((int)pi);
            ArchiveTreeEntry group;
            group.fullPath = protoPath;
            group.name = protoName;
            group.parentLocalIdx = parent;
            group.isMesh = false;
            group.isInstancerPrototype = true;
            group.sampleCount = 0;
            group.instanceCount = (p.instanceCount > 0)
                ? p.instanceCount : (int)(p.restTransforms.size() / 16);
            int groupVerts = 0;
            for (std::size_t k = 0; k < p.meshIndices.size(); ++k) {
                const int mi = p.meshIndices[k];
                groupVerts += (mi >= 0 && mi < (int)data.meshes.size() &&
                               data.meshes[mi].mesh)
                                  ? (int)data.meshes[mi].mesh->numVertices : 0;
            }
            group.numVertices = groupVerts;
            const int groupIdx = (int)out.size();
            out.push_back(group);

            for (std::size_t k = 0; k < p.meshIndices.size(); ++k) {
                const int mi = p.meshIndices[k];
                const std::string meshPath =
                    (k < p.meshPaths.size() && !p.meshPaths[k].empty())
                        ? p.meshPaths[k]
                        : protoPath + "/mesh_" + std::to_string((int)k);
                const std::string meshName =
                    (k < p.meshNames.size() && !p.meshNames[k].empty())
                        ? p.meshNames[k]
                        : "mesh_" + std::to_string((int)k);
                ArchiveTreeEntry child;
                child.fullPath = meshPath;
                child.name = meshName;
                child.parentLocalIdx = groupIdx;
                child.isMesh = true;
                child.sampleCount = 0;
                child.numVertices = (mi >= 0 && mi < (int)data.meshes.size() &&
                                     data.meshes[mi].mesh)
                                        ? (int)data.meshes[mi].mesh->numVertices : 0;
                out.push_back(child);
            }
        }
    }
    // Cameras / lights discovered in the file (e.g. USD) are listed at the
    // root of the tree so the Archive Contents shows the full scene, even
    // though they are not emitted as geometry.
    for (std::size_t i = 0; i < data.sceneObjects.size(); ++i) {
        const GeoArchiveSceneObject& o = data.sceneObjects[i];
        ArchiveTreeEntry te;
        te.fullPath = o.path;
        const bool isCam = (o.type == "Camera");
        te.name = (isCam ? "[Camera] " : "[Light] ") + o.name;
        te.parentLocalIdx = -1;
        te.isMesh = false;
        te.sampleCount = 0;
        te.numVertices = 0;
        te.isSceneObject = true;
        out.push_back(te);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Morph Weights (glTF shape keys / FBX blend shapes)
// ---------------------------------------------------------------------------

void
ReadGeo::collectMorphTargets(std::vector<GeoMorphTargetRef>* out) const
{
    // Caller holds _meshMutex (guards rt.data). Distinct sets over ALL meshes
    // of the parsed file (both emission modes need this — the multi-emit
    // mode's filtered-out meshes must keep their shapes addressable, and in
    // single mode meshEntries lists the full isMesh set identically).
    if (!out) return;
    out->clear();
    if (!_imp->sceneLoaded) return;
    const GeoArchiveResult& data = _imp->rt.data;

    std::set<const GeoMorphSet*> seen;
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        if (!nd.isMesh) continue;
        if (nd.meshIndex < 0 || nd.meshIndex >= (int)data.meshes.size()) continue;
        const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
        if (!md.morphs || md.morphs->targets.empty()) continue;
        if (!seen.insert(md.morphs.get()).second) continue;
        const GeoMorphSet& ms = *md.morphs;
        for (std::size_t t = 0; t < ms.targets.size(); ++t) {
            GeoMorphTargetRef ref;
            ref.setId = ms.id;
            ref.targetIdx = (int)t;
            ref.restWeight = (t < ms.restWeights.size()) ? ms.restWeights[t] : 0.0f;
            ref.label = ms.targets[t].name.empty()
                ? (std::string("target ") + std::to_string(t + 1))
                : ms.targets[t].name;
            // Prefix with the owning part: multi-set files repeat target
            // names ("target 1" fallbacks), and knob labels must stay
            // distinguishable in the panel.
            const std::string& part = nd.fullPath.empty() ? nd.name : nd.fullPath;
            if (!part.empty()) {
                ref.label = part + ": " + ref.label;
            }
            out->push_back(ref);
        }
    }
}

bool
ReadGeo::syncMorphWeightKnobs(const std::vector<GeoMorphTargetRef>& targets)
{
    // Caller holds _meshMutex; runs on the GUI thread (knob add/delete assert
    // it). The morphW<i> script names are index-stable: identical lists keep
    // knob values (project-load flow), a changed list resets them to the new
    // rest weights (file-change flow).
    const std::string newList = geoArchiveEncodeMorphList(targets);
    KnobStringPtr mn = _imp->morphNames.lock();
    const std::string oldList = mn ? mn->getValue() : std::string();
    const bool listChanged = (newList != oldList);

    KnobPagePtr page = _imp->filePage.lock();
    bool structureChanged = false;

    // Shrink from the end so the remaining indices stay stable.
    while (_imp->morphWeightKnobs.size() > targets.size()) {
        KnobDoublePtr k = _imp->morphWeightKnobs.back().lock();
        _imp->morphWeightKnobs.pop_back();
        _imp->morphKnobSetIds.pop_back();
        _imp->morphKnobTargetIdx.pop_back();
        if (k) {
            if (page) page->removeKnob(k.get());
            deleteKnob(k.get(), false);
        }
        structureChanged = true;
    }

    for (std::size_t i = 0; i < targets.size(); ++i) {
        KnobDoublePtr k;
        if (i < _imp->morphWeightKnobs.size()) {
            k = _imp->morphWeightKnobs[i].lock();
        }
        if (!k) {
            const std::string label = targets[i].label.empty()
                ? ("Morph " + std::to_string(i + 1)) : targets[i].label;
            k = AppManager::createKnob<KnobDouble>(this, tr(label.c_str()));
            k->setName("morphW" + std::to_string(i));
            k->setDefaultValue(targets[i].restWeight);
            k->setAnimationEnabled(true);
            k->setMinimum(0.0);
            k->setMaximum(1.0);
            k->setDisplayMinimum(0.0);
            k->setDisplayMaximum(1.0);
            k->setHintToolTip(tr("Weight of this morph target (shape key). 0 = rest "
                                 "pose, 1 = fully applied. Only used when Use File "
                                 "Morph Weights is off."));
            if (page) page->addKnob(k);
            _imp->morphWeightKnobs.push_back(k);
            structureChanged = true;
        }
        k->setLabel(targets[i].label);
        if (i >= _imp->morphKnobSetIds.size()) {
            _imp->morphKnobSetIds.push_back(targets[i].setId);
            _imp->morphKnobTargetIdx.push_back(targets[i].targetIdx);
        } else {
            _imp->morphKnobSetIds[i] = targets[i].setId;
            _imp->morphKnobTargetIdx[i] = targets[i].targetIdx;
        }
        _imp->morphWeightKnobs[i] = k;
        if (listChanged) {
            // Reset to the new file's rest weight when the target list
            // changed (a saved value from another file would apply to a
            // different shape key). During a project load this is a no-op:
            // the list matches the saved one and loadKnobs already restored
            // the values.
            k->setValue(targets[i].restWeight);
        }
    }

    if (mn && listChanged) {
        mn->setValue(newList);
    }

    // NOTE: the caller calls recreateKnobs(true) when this returns true —
    // ReadGeoArchive must do that AFTER releasing its archive mutex (the
    // panel refresh must not run under the lock).
    return structureChanged;
}

void
ReadGeo::applyMorphOverrideAt(double time) const
{
    // Caller holds _meshMutex. Fill the runtime's override store from the
    // weight knobs; the evaluators read it inside ensureFrameState. When Use
    // File Morph Weights is on (the default) this is a no-op and the file's
    // animated/rest weights apply.
    ReadGeoPrivate* imp = _imp.get();
    KnobBoolPtr uf = imp->useFileMorphWeights.lock();
    const bool overrideOn = uf && !uf->getValue();
    imp->rt.morphOverrideEnabled = overrideOn;
    if (!overrideOn) {
        imp->rt.morphOverrideWeights.clear();
        return;
    }
    imp->rt.morphOverrideWeights.clear();
    for (std::size_t i = 0; i < imp->morphWeightKnobs.size(); ++i) {
        KnobDoublePtr k = imp->morphWeightKnobs[i].lock();
        if (!k || i >= imp->morphKnobSetIds.size() || i >= imp->morphKnobTargetIdx.size()) {
            continue;
        }
        const int setId = imp->morphKnobSetIds[i];
        const int tIdx = imp->morphKnobTargetIdx[i];
        if (setId < 0 || tIdx < 0) continue;
        std::vector<float>& v = imp->rt.morphOverrideWeights[setId];
        if ((std::size_t)tIdx >= v.size()) {
            v.resize((std::size_t)tIdx + 1, 0.0f);
        }
        v[(std::size_t)tIdx] = (float)k->getValueAtTime(time);
    }
}

bool
ReadGeo::getSceneNodeAt(int idx, double time,
                        std::string& outName,
                        int& outParentLocalIndex,
                        bool& outIsMesh,
                        float outLocalMatrix[16]) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (!_imp->sceneLoaded || idx < 0) {
        return false;
    }
    // Alembic multi-emit guards against the engine's own filtered list —
    // _imp->visible is empty for a plain .abc load.
    if (_imp->abcLoaded) {
        if (idx >= (int)_imp->abcVisible.size()) return false;
    } else if (idx >= (int)_imp->visible.size()) {
        return false;
    }

    // Alembic multi-emit: the engine's own walk (visible-ancestor attachment
    // + filtered-ancestor folding, ReadAlembicArchive::getSceneNodeAt).
    if (_imp->abcLoaded && idx < (int)_imp->abcVisible.size()) {
        const int srcIdx = _imp->abcVisible[idx];
        const RgAbcEntry& e = _imp->abcEntries[srcIdx];
        outName = e.fullPath;
        outIsMesh = e.isMesh;
        rgAbcEntryLocalAt(e, time, 0, 0, _imp->abcSourceFps,
                          archiveFps(), outLocalMatrix);

        outParentLocalIndex = -1;
        int p = e.parentIndex;
        while (p >= 0 && p < (int)_imp->abcEntries.size()) {
            int pv = -1;
            for (int v = 0; v < (int)_imp->abcVisible.size(); ++v) {
                if (_imp->abcVisible[v] == p) { pv = v; break; }
            }
            if (pv >= 0) {
                outParentLocalIndex = pv;
                break;
            }
            float pl[16];
            rgAbcEntryLocalAt(_imp->abcEntries[p], time, 0, 0,
                              _imp->abcSourceFps, archiveFps(), pl);
            float folded[16];
            geoArchiveMatMul(pl, outLocalMatrix, folded);
            std::memcpy(outLocalMatrix, folded, 16 * sizeof(float));
            p = _imp->abcEntries[p].parentIndex;
        }
        return true;
    }

    const int srcIdx = _imp->visible[idx];
    const GeoArchiveNodeData& nd = _imp->rt.data.nodes[srcIdx];

    outName = nd.fullPath;
    outIsMesh = nd.isMesh;

    // File-sequence mode: sample the frame file's runtime (frame-zero
    // evaluation; the frameOffset knob does not remap — ReadGeoArchive).
    GeoArchiveRuntime* actRt = &_imp->rt;
    std::shared_ptr<GeoArchiveRuntime> frameRt;
    if (_imp->seq.isSequence) {
        bool fallback = true;
        frameRt = ensureSequenceFrameArch(time, &fallback);
        if (frameRt && !fallback) {
            actRt = frameRt.get();
        } else {
            frameRt.reset();
        }
    }
    // frame-zero evaluation time (nodeLocalAt f = time - 1 - offset = 0)
    const double seqSampleTime = 1.0;

    // Baked mesh entries emit in world space attached to the archive root —
    // the world transform went into the vertices, so the chain must not
    // apply again.
    if (actRt->bakeMeshWorld && nd.isMesh) {
        outParentLocalIndex = -1;
        geoArchiveMatIdentity(outLocalMatrix);
        return true;
    }
    const double fps = archiveFps();
    const int frameOffset = _imp->frameOffset.lock() ? _imp->frameOffset.lock()->getValue() : 0;

    // USD archive (animated / skinned): hand the SceneGraph the FULL world
    // matrix that the renderers and the merged single-mesh path already use
    // (worldMatrixAt, which composes the parent chain + root normalization).
    // SceneGraph then attaches the entry at the archive root with parent -1, so
    // it does not have to re-compose per-entry parent chains over time — that
    // re-composition drifted parts with a large local offset (shoes/garments)
    // and flickered in the 3D viewport. Renderers/merged are unchanged.
    if (!frameRt && actRt->isUsd) {
        float world[16];
        actRt->worldMatrixAt(srcIdx, time, fps, frameOffset, world);
        std::memcpy(outLocalMatrix, world, sizeof(world));
        outParentLocalIndex = -1;
        return true;
    }

    // Morph-weight override: fill the override store BEFORE nodeLocalAt
    // triggers ensureFrameState so a lazily-built frame embeds the user's
    // weights. Skipped in sequence mode: the per-frame files' own weights win.
    if (!frameRt) {
        const int key = (int)std::floor(time - 1.0 - (double)frameOffset);
        applyMorphOverrideAt((double)(key > 0 ? key : 0) + 1.0 + (double)frameOffset);
    }

    // The entry's own local matrix.
    if (frameRt) {
        actRt->nodeLocalAt(srcIdx, seqSampleTime, fps, 0, outLocalMatrix);
    } else {
        actRt->nodeLocalAt(srcIdx, time, fps, frameOffset, outLocalMatrix);
    }

    // Parent mapping + root normalization (ReadGeoArchive policy: fold
    // filtered-out intermediates into the entry's local and attach to the
    // nearest VISIBLE ancestor; root-level entries fold the format-level
    // root normalization so every chain composes it exactly once at the top).
    outParentLocalIndex = -1;
    bool attachRoot = (nd.parentIndex < 0);
    int p = nd.parentIndex;
    while (p >= 0 && p < (int)actRt->data.nodes.size()) {
        int pv = -1;
        for (int v = 0; v < (int)_imp->visible.size(); ++v) {
            if (_imp->visible[v] == p) { pv = v; break; }
        }
        if (pv >= 0) {
            outParentLocalIndex = pv;
            break;
        }
        float pl[16];
        if (frameRt) {
            actRt->nodeLocalAt(p, seqSampleTime, fps, 0, pl);
        } else {
            actRt->nodeLocalAt(p, time, fps, frameOffset, pl);
        }
        float folded[16];
        geoArchiveMatMul(pl, outLocalMatrix, folded);
        std::memcpy(outLocalMatrix, folded, 16 * sizeof(float));
        attachRoot = true;
        p = actRt->data.nodes[p].parentIndex;
    }
    if (attachRoot && actRt->data.rootMatrix.size() == 16) {
        float folded[16];
        geoArchiveMatMul(actRt->data.rootMatrix.data(), outLocalMatrix, folded);
        std::memcpy(outLocalMatrix, folded, 16 * sizeof(float));
    }
    return true;
}

MeshDataPtr
ReadGeo::getMeshDataAt(int idx, double time) const
{
    // Wireframe edges: the multi-emit payload producers (glTF/FBX frame
    // evaluation, OBJ multi, abc engine) never built edgeIndices — the
    // 3D viewport's wire/shaded-wire draws read mesh->edgeIndices and
    // showed nothing. The viewport builds them lazily (budgeted) instead; doing
    // single-mesh merged path in geoBuildSceneMeshCore, wrt faceIndices);
    // edges are derived from topology only, so the in-place per-frame
    // vertex mutation is unaffected and the cached payloads stay valid.
    // The edge build mutates a CACHED payload, so it must happen under the
    // same mesh mutex the impl (and its callers) run under.
    std::lock_guard<std::mutex> lk(_meshMutex);
    return getMeshDataAtImpl(idx, time);
}

MeshDataPtr
ReadGeo::getMeshDataAtImpl(int idx, double time) const
{
    // Lock is taken by getMeshDataAt (its edge build mutates cached payloads).
    if (!_imp->sceneLoaded || idx < 0) {
        return MeshDataPtr();
    }
    if (_imp->abcLoaded) {
        if (idx >= (int)_imp->abcVisible.size()) return MeshDataPtr();
    } else if (idx >= (int)_imp->visible.size()) {
        return MeshDataPtr();
    }

    // Alembic multi-emit: the engine's per-time payload (in-place vertex
    // mutation rule; sequence frames come from their own parsed engine).
    if (_imp->abcLoaded && idx < (int)_imp->abcVisible.size()) {
        const int srcIdx = _imp->abcVisible[idx];
        if (_imp->seq.isSequence && time >= 0.0) {
            bool fallback = true;
            std::shared_ptr<RgAbcFrame> frameRt = ensureAbcSequenceFrame(time, &fallback);
            if (frameRt && !fallback) {
                return rgAbcMeshAt(frameRt->entries[srcIdx], 0.0, 0, 0,
                                   frameRt->sourceFps, archiveFps());
            }
            // frame unavailable — hold the reference frame's payload
            return rgAbcMeshAt(_imp->abcEntries[srcIdx], time, 0, 0,
                               _imp->abcSourceFps, archiveFps());
        }
        return rgAbcMeshAt(_imp->abcEntries[srcIdx], time, 0, 0,
                           _imp->abcSourceFps, archiveFps());
    }

    const int srcIdx = _imp->visible[idx];
    const GeoArchiveNodeData& nd = _imp->rt.data.nodes[srcIdx];
    if (!nd.isMesh || nd.meshIndex < 0 || nd.meshIndex >= (int)_imp->rt.data.meshes.size()) {
        return MeshDataPtr();
    }
    const GeoArchiveMeshData& md = _imp->rt.data.meshes[nd.meshIndex];
    if (!md.mesh) return MeshDataPtr();

    // File-sequence mode gates every entry through its frame file's parse
    // (topology/positions may change per frame); rest queries (time < 0)
    // serve the reference file's data.
    if (_imp->seq.isSequence && time < 0.0) {
        return md.mesh;
    }
    // Entries whose payload depends on the frame evaluation: skinned
    // (CPU skinning), baked (world bake), and morph-carrying RIGID meshes.
    // Multi-emit never bakes (rt.bakeMeshWorld is false there), so a static
    // archive mesh must not be pulled through ensureFrameState every frame.
    const bool bakeOn = _imp->rt.bakeMeshWorld;
    const bool needsFrame = (md.skinIndex >= 0) || bakeOn ||
                            !md.animTimes.empty() ||
                            (md.morphs && !md.morphs->targets.empty());
    if (!_imp->seq.isSequence && (!needsFrame || time < 0.0)) {
        return md.mesh;
    }
    if (_imp->seq.isSequence) {
        bool fallback = true;
        std::shared_ptr<GeoArchiveRuntime> frameRt = ensureSequenceFrameArch(time, &fallback);
        if (frameRt && !fallback) {
            std::shared_ptr<const GeoArchiveFrameEval> st =
                frameRt->ensureFrameState(archiveFps(), 0);
            if (nd.meshIndex < (int)st->deformed.size() && st->deformed[nd.meshIndex]) {
                return st->deformed[nd.meshIndex];
            }
            // Frame payload missing for this entry: serve the frame file's
            // rest mesh (same file, static content).
            if (nd.meshIndex >= 0 && nd.meshIndex < (int)frameRt->data.meshes.size() &&
                frameRt->data.meshes[nd.meshIndex].mesh) {
                return frameRt->data.meshes[nd.meshIndex].mesh;
            }
        }
        return md.mesh; // frame unavailable — hold the reference frame
    }

    // Skinned/morph/baked: per-frame evaluation via the frame cache.
    const int frameOffset = _imp->frameOffset.lock() ? _imp->frameOffset.lock()->getValue() : 0;
    int key = (int)std::floor(time - 1.0 - (double)frameOffset);
    if (key < 0) key = 0;
    applyMorphOverrideAt((double)(key + 1) + (double)frameOffset);
    std::shared_ptr<const GeoArchiveFrameEval> st =
        _imp->rt.ensureFrameState(archiveFps(), key);
    if (nd.meshIndex < (int)st->deformed.size() && st->deformed[nd.meshIndex]) {
        return st->deformed[nd.meshIndex];
    }
    return md.mesh;
}

bool
ReadGeo::getEntryWorldMatrix(int idx, double time, float outWorld[16]) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (!_imp->sceneLoaded || idx < 0) {
        return false;
    }
    if (_imp->abcLoaded) {
        if (idx >= (int)_imp->abcVisible.size()) return false;
    } else if (idx >= (int)_imp->visible.size()) {
        return false;
    }

    // Alembic multi-emit: engine world matrix (chain composition; no bake
    // post-pass in abc mode — the legacy node has none).
    if (_imp->abcLoaded && idx < (int)_imp->abcVisible.size()) {
        const int srcIdx = _imp->abcVisible[idx];
        if (_imp->seq.isSequence && time >= 0.0) {
            bool fallback = true;
            std::shared_ptr<RgAbcFrame> frameRt = ensureAbcSequenceFrame(time, &fallback);
            if (frameRt && !fallback) {
                rgAbcEntryWorldAt(frameRt->entries, srcIdx, 1.0, 0, 0,
                                  frameRt->sourceFps, archiveFps(), outWorld);
                return true;
            }
            // frame unavailable — hold the reference file's state
        }
        rgAbcEntryWorldAt(_imp->abcEntries, srcIdx, time, 0, 0,
                          _imp->abcSourceFps, archiveFps(), outWorld);
        return true;
    }

    const int srcIdx = _imp->visible[idx];

    // File-sequence mode: the world matrix comes from the frame file's
    // runtime (its frame-zero state); the sequence owns the timing.
    if (_imp->seq.isSequence && time >= 0.0) {
        bool fallback = true;
        std::shared_ptr<GeoArchiveRuntime> frameRt = ensureSequenceFrameArch(time, &fallback);
        if (frameRt && !fallback) {
            const bool bakeF = _imp->bakeTransforms.lock() &&
                               _imp->bakeTransforms.lock()->getValue();
            if (bakeF && frameRt->data.nodes[srcIdx].isMesh) {
                geoArchiveMatIdentity(outWorld);
                return true;
            }
            frameRt->worldMatrixAt(srcIdx, 1.0, archiveFps(), 0, outWorld);
            return true;
        }
        // Frame unavailable: hold the reference file's state below.
    }

    // Baked mesh entries are world-space payloads parented to the root —
    // their entry world matrix is identity by construction.
    const bool bakeOn = _imp->bakeTransforms.lock() &&
                        _imp->bakeTransforms.lock()->getValue();
    if (bakeOn && _imp->rt.data.nodes[srcIdx].isMesh) {
        geoArchiveMatIdentity(outWorld);
        return true;
    }

    // Morph-weight override: fill the store before worldMatrixAt's potential
    // ensureFrameState (same key mapping as getSceneNodeAt).
    {
        const int frameOffset = _imp->frameOffset.lock() ? _imp->frameOffset.lock()->getValue() : 0;
        const int key = (int)std::floor(time - 1.0 - (double)frameOffset);
        applyMorphOverrideAt((double)(key > 0 ? key : 0) + 1.0 + (double)frameOffset);
    }

    const int frameOffset = _imp->frameOffset.lock() ? _imp->frameOffset.lock()->getValue() : 0;
    _imp->rt.worldMatrixAt(_imp->visible[idx], time, archiveFps(), frameOffset, outWorld);
    return true;
}

bool
ReadGeo::getRootMatrix(float outRoot[16]) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    // Alembic multi-emit: no format-level root normalization (identity).
    if (_imp->abcLoaded) {
        geoArchiveMatIdentity(outRoot);
        return false;
    }
    if (!_imp->sceneLoaded || _imp->rt.data.rootMatrix.size() != 16) {
        geoArchiveMatIdentity(outRoot);
        return false;
    }
    std::memcpy(outRoot, _imp->rt.data.rootMatrix.data(), 16 * sizeof(float));
    return true;
}

MaterialProvider*
ReadGeo::getEntryMaterialProvider(int idx) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    // idx is the VISIBLE entry index — remap to the full-archive node index
    // before touching rt.data (ReadGeoArchive: resolving the visible index
    // directly re-shuffled materials when subtrees were filtered out).
    // Alembic multi-emit: abc carries no entry materials (the legacy node
    // serves the connected input via the node's own getters) — no provider.
    if (_imp->abcLoaded) {
        return nullptr;
    }
    if (!_imp->sceneLoaded || idx < 0 || idx >= (int)_imp->visible.size()) return nullptr;
    const int srcIdx = _imp->visible[idx];
    if (srcIdx < 0 || srcIdx >= (int)_imp->rt.data.nodes.size()) return nullptr;
    const GeoArchiveNodeData& nd = _imp->rt.data.nodes[srcIdx];
    if (!nd.isMesh || nd.meshIndex < 0 || nd.meshIndex >= (int)_imp->rt.data.meshes.size()) {
        return nullptr;
    }

    // Cached adapter? Keyed by the FULL node index so the cache survives
    // visibility changes.
    std::map<int, std::shared_ptr<RGEntryMaterialAdapter>>::const_iterator it =
        _imp->entryMaterials.find(srcIdx);
    if (it != _imp->entryMaterials.end()) return it->second.get();

    const GeoArchiveMeshData& md = _imp->rt.data.meshes[nd.meshIndex];
    if (md.materialIndex < 0 ||
        md.materialIndex >= (int)_imp->rt.data.materials.size() ||
        !_imp->rt.data.materials[md.materialIndex].present) {
        return nullptr;
    }

    std::shared_ptr<RGEntryMaterialAdapter> adapter =
        std::make_shared<RGEntryMaterialAdapter>(_imp->rt.data.materials[md.materialIndex]);
    _imp->entryMaterials[srcIdx] = adapter;
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        const GeoImportMaterial& m = _imp->rt.data.materials[md.materialIndex];
        std::fprintf(stderr,
            "[RG-MAT] entry provider idx=%d src=%d mat=%d base=(%.4f,%.4f,%.4f) present=%d\n",
            idx, srcIdx, md.materialIndex,
            m.baseColor[0], m.baseColor[1], m.baseColor[2], (int)m.present);
        std::fflush(stderr);
    }
    return adapter.get();
}

bool
ReadGeo::isInstancerAt(int idx) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded || !_imp->sceneLoaded) return false;
    if (idx < 0 || idx >= (int)_imp->visible.size()) return false;
    const int srcIdx = _imp->visible[idx];
    if (srcIdx < 0 || srcIdx >= (int)_imp->rt.data.nodes.size()) return false;
    const GeoArchiveNodeData& nd = _imp->rt.data.nodes[srcIdx];
    return nd.isInstancer && nd.instancerIndex >= 0 &&
           nd.instancerIndex < (int)_imp->rt.data.instancers.size();
}

bool
ReadGeo::getInstancerAt(int idx, GeoArchiveInstancerData& out) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded || !_imp->sceneLoaded) return false;
    if (idx < 0 || idx >= (int)_imp->visible.size()) return false;
    const int srcIdx = _imp->visible[idx];
    if (srcIdx < 0 || srcIdx >= (int)_imp->rt.data.nodes.size()) return false;
    const GeoArchiveNodeData& nd = _imp->rt.data.nodes[srcIdx];
    if (!nd.isInstancer || nd.instancerIndex < 0 ||
        nd.instancerIndex >= (int)_imp->rt.data.instancers.size()) {
        return false;
    }
    out = _imp->rt.data.instancers[nd.instancerIndex];
    return true;
}

MeshDataPtr
ReadGeo::getMeshDataByMeshIndex(int meshIndex, double /*time*/) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded || !_imp->sceneLoaded) return MeshDataPtr();
    const GeoArchiveResult& data = _imp->rt.data;
    if (meshIndex < 0 || meshIndex >= (int)data.meshes.size()) {
        return MeshDataPtr();
    }
    const GeoArchiveMeshData& md = data.meshes[meshIndex];
    if (!md.mesh) return MeshDataPtr();
    // Native-instancer prototype meshes are emitted by the OpenUSD helper as
    // pre-baked static samples (the prototype subtree transform is baked into
    // the vertices); serve that persistent payload. Per-frame prototype
    // deformation is a later phase.
    return md.mesh;
}

MaterialProvider*
ReadGeo::getMeshMaterialProviderByMeshIndex(int meshIndex) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded || !_imp->sceneLoaded) return nullptr;
    if (meshIndex < 0 || meshIndex >= (int)_imp->rt.data.meshes.size()) {
        return nullptr;
    }
    std::map<int, std::shared_ptr<RGEntryMaterialAdapter> >::const_iterator it =
        _imp->meshMaterials.find(meshIndex);
    if (it != _imp->meshMaterials.end()) return it->second.get();
    const GeoArchiveMeshData& md = _imp->rt.data.meshes[meshIndex];
    if (md.materialIndex < 0 ||
        md.materialIndex >= (int)_imp->rt.data.materials.size() ||
        !_imp->rt.data.materials[md.materialIndex].present) {
        return nullptr;
    }
    std::shared_ptr<RGEntryMaterialAdapter> adapter =
        std::make_shared<RGEntryMaterialAdapter>(_imp->rt.data.materials[md.materialIndex]);
    _imp->meshMaterials[meshIndex] = adapter;
    return adapter.get();
}

// --- Single-mode merged mesh per-face file materials (Cycles) ----------------

int
ReadGeo::getMergedMaterialCount() const
{
    // Callers may hold this while a merged build is on the stack — the list
    // itself is written under _meshMutex in buildSceneMesh (same mutex, so
    // the read is consistent), and sceneLoaded/abcLoaded gate the payload.
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded) return 0;
    if (!_imp->sceneLoaded) return 0;
    return (int)_imp->mergedMaterialList.size();
}

MaterialProvider*
ReadGeo::getMergedMaterialProvider(int i) const
{
    std::lock_guard<std::mutex> lk(_meshMutex);
    if (_imp->abcLoaded || !_imp->sceneLoaded ||
        i < 0 || i >= (int)_imp->mergedMaterialList.size()) {
        return nullptr;
    }
    if (i < (int)_imp->mergedMaterialAdapters.size() &&
        _imp->mergedMaterialAdapters[i]) {
        return _imp->mergedMaterialAdapters[i].get();
    }
    const int matIdx = _imp->mergedMaterialList[i];
    if (matIdx < 0 || matIdx >= (int)_imp->rt.data.materials.size() ||
        !_imp->rt.data.materials[matIdx].present) {
        return nullptr;
    }
    // The merged-slot adapter layers the node's material knobs over the file
    // scalars LIVE once the knob mirror has diverged (Material tab was inert
    // in one-mesh mode — RGMergedSlotMaterialAdapter); the cached adapter
    // re-evaluates the divergence at every getter call, so knob drags show
    // up without a reload.
    std::shared_ptr<RGMergedSlotMaterialAdapter> adapter =
        std::make_shared<RGMergedSlotMaterialAdapter>(_imp->rt.data.materials[matIdx], this);
    _imp->mergedMaterialAdapters.resize(i + 1);
    _imp->mergedMaterialAdapters[i] = adapter;
    return adapter.get();
}

// --- Import Cameras / Import Lights (USD) -----------------------------------

namespace {

bool
rgIsUsdPath(const std::string& path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = path.substr(dot);
    std::transform(e.begin(), e.end(), e.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz";
}

void
rgSetDouble(const NodePtr& n, const char* name, double v)
{
    if (KnobDoublePtr k = std::dynamic_pointer_cast<KnobDouble>(n->getKnobByName(name))) {
        k->setValue(v);
    }
}

void
rgSetChoice(const NodePtr& n, const char* name, int v)
{
    if (KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(n->getKnobByName(name))) {
        k->setValue(v);
    }
}

void
rgSetColor(const NodePtr& n, const char* name, double r, double g, double b)
{
    if (KnobColorPtr k = std::dynamic_pointer_cast<KnobColor>(n->getKnobByName(name))) {
        k->setValue(r, ViewSpec::all(), 0);
        k->setValue(g, ViewSpec::all(), 1);
        k->setValue(b, ViewSpec::all(), 2);
    }
}

void
rgSetFile(const NodePtr& n, const char* name, const std::string& v)
{
    if (KnobFilePtr k = std::dynamic_pointer_cast<KnobFile>(n->getKnobByName(name))) {
        k->setValue(v);
    }
}

// Decompose a column-major world matrix into translation + Euler XYZ degrees
// (rotation columns normalised so a scaled parent doesn't skew the angles).
void
rgWorldToTRS(const float world[16], double& tx, double& ty, double& tz,
             double& rx, double& ry, double& rz)
{
    tx = world[12];
    ty = world[13];
    tz = world[14];
    double m[3][3];
    for (int c = 0; c < 3; ++c) {
        const double len = std::sqrt((double)world[c * 4 + 0] * world[c * 4 + 0] +
                                     (double)world[c * 4 + 1] * world[c * 4 + 1] +
                                     (double)world[c * 4 + 2] * world[c * 4 + 2]);
        const double inv = len > 1e-12 ? 1.0 / len : 1.0;
        for (int r = 0; r < 3; ++r) m[r][c] = world[c * 4 + r] * inv;
    }
    RotationConventions::decompose(m, rx, ry, rz);
}

// --- imported-object Scene3D tree layout -----------------------------------
//
// Scene3D has a fixed input count (SCENE3D_MAX_INPUTS). When a USD file has
// more cameras+lights than one Scene3D can hold, they are grouped under child
// Scene3D nodes, and those children feed the tagged top scene - a per-level
// tree so every imported object stays reachable (never dropped). On each
// import click the existing leaves are re-gathered from the tree and the whole
// layout is rebuilt, so cameras + lights from separate clicks end up in ONE
// tree.

bool
rgIsGroupNode(const NodePtr& n)
{
    return n && n->getPluginID() == std::string(PLUGINID_NATRON_GROUP3D);
}

bool
rgIsContainerNode(const NodePtr& n)
{
    if (!n) return false;
    const std::string id = n->getPluginID();
    return id == std::string(PLUGINID_NATRON_SCENE3D) ||
           id == std::string(PLUGINID_NATRON_GROUP3D);
}

// Number of CHILD inputs (Group3D has an extra "axis" input at the end, which
// is a parent transform, not a member - excluding it keeps the axis link).
int
rgContainerChildCount(const NodePtr& n)
{
    if (!n) return 0;
    EffectInstancePtr e = n->getEffectInstance();
    if (!e) return 0;
    int ni = e->getNInputs();
    if (rgIsGroupNode(n)) --ni;   // drop the axis input
    return ni > 0 ? ni : 0;
}

// Collect the non-container leaves reachable from `scene` (recursing into
// nested Scene3D / Group3D containers). Deduped by pointer via `seen`.
void
rgGatherSceneLeaves(const NodePtr& scene, int /*cap*/,
                    std::vector<NodePtr>* out, std::set<Node*>* seen)
{
    if (!scene) return;
    const int n = rgContainerChildCount(scene);
    for (int i = 0; i < n; ++i) {
        NodePtr in = scene->getInput(i);
        if (!in) continue;
        if (rgIsContainerNode(in)) {
            rgGatherSceneLeaves(in, 0, out, seen);
        } else if (seen->insert(in.get()).second) {
            out->push_back(in);
        }
    }
}

// Lay `leaves` out across the tagged top Scene3D and nested Group3D
// containers. The top keeps `cap-1` leaves and gives its last slot to a child
// whenever more remain; the child does the same, giving unbounded capacity.
//
// IMPORTANT: overflow containers are Group3D, NOT nested Scene3D. The renderers
// (ScanlineRender's light/geo walk, SceneGraph) recurse Group3D containers but
// a nested Scene3D input is opaque to them, so its lights/geometry silently
// never reach the render - that was the "not all lights connected" report.
// Existing child containers in the tree are reused (gathered before
// disconnecting) so repeat imports do not pile up orphans.
void
rgRelayoutSceneTree(const AppInstancePtr& app, const NodeCollectionPtr& grp,
                    const NodePtr& top, const std::vector<NodePtr>& leaves,
                    int cap, double px, double py,
                    std::vector<NodePtr>* outGroups = 0)
{
    if (!top || cap < 2) return;

    std::vector<NodePtr> pool;
    std::set<Node*> seen;
    std::function<void(const NodePtr&)> gather = [&](const NodePtr& s) {
        if (!s || !seen.insert(s.get()).second) return;
        pool.push_back(s);
        const int n = rgContainerChildCount(s);
        for (int i = 0; i < n; ++i) {
            NodePtr in = s->getInput(i);
            if (rgIsContainerNode(in)) gather(in);
        }
    };
    gather(top);

    // Drop every old child connection so we can re-lay the tree from scratch.
    for (std::size_t s = 0; s < pool.size(); ++s) {
        const int n = rgContainerChildCount(pool[s]);
        for (int i = 0; i < n; ++i) {
            if (pool[s]->getInput(i)) pool[s]->disconnectInput(i);
        }
    }

    std::size_t poolIdx = 0;
    NodePtr cur = pool[poolIdx];
    std::size_t leaf = 0;
    int level = 0;
    while (leaf < leaves.size()) {
        int childCap = rgContainerChildCount(cur);
        if (childCap < 2) break;
        const int remaining = (int)(leaves.size() - leaf);
        int place = remaining <= childCap ? remaining : (childCap - 1);
        for (int k = 0; k < place && leaf < leaves.size(); ++k) {
            cur->connectInput(leaves[leaf], k);
            ++leaf;
        }
        if (leaf >= leaves.size()) break;

        // Reuse an existing Group3D container if the pool has one; SKIP reused
        // Scene3D children (from builds that nested Scene3D) - they are opaque
        // to the renderers, so we leave them disconnected (empty) and make a
        // Group3D instead. This also migrates old projects on the next import.
        NodePtr child;
        while (poolIdx + 1 < pool.size()) {
            ++poolIdx;
            if (rgIsGroupNode(pool[poolIdx])) { child = pool[poolIdx]; break; }
        }
        if (!child) {
            CreateNodeArgs sArgs(PLUGINID_NATRON_GROUP3D, grp);
            sArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            sArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
            sArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            child = app->createNode(sArgs);
            if (!child) break;
            child->setLabel("USD_SceneGroup_" + std::to_string(level + 1));
            if (KnobIPtr bb = child->getKnobByName("showBBox")) {
                if (KnobBoolPtr b = std::dynamic_pointer_cast<KnobBool>(bb)) {
                    b->setValue(false);
                }
            }
            pool.push_back(child);
            poolIdx = pool.size() - 1;
        }
        // Overflow Group3D chain sits in the top row to the LEFT of the
        // Scene3D, so the green output node always stays at the upper-right.
        child->setPosition(px - 320.0 - 300.0 * (double)level, py);
        cur->connectInput(child, place); // slot right after the placed leaves
        if (outGroups) outGroups->push_back(child);
        cur = child;
        ++level;
    }
}

// Build a self-contained, minimal archive for ONE mesh part: the ancestor
// chain from the part's mesh node up to the archive root (parent links
// preserved, indices renumbered) plus that single mesh. The heavy vertex
// payload is SHARED (GeoArchiveMeshData::mesh is a shared_ptr), so N part
// nodes cost N tiny node lists, not N full-file copies — the memory half of
// the Re-build Materials fix. rootMatrix is carried so the baked world matrix
// matches the source file exactly. Static only: no stage / anims.
GeoArchiveResult
rgBuildMinimalPartArchive(const GeoArchiveResult& full, int meshNodeIdx)
{
    GeoArchiveResult out;
    if (meshNodeIdx < 0 || meshNodeIdx >= (int)full.nodes.size()) return out;
    const GeoArchiveNodeData& meshNd = full.nodes[meshNodeIdx];
    if (!meshNd.isMesh || meshNd.meshIndex < 0 ||
        meshNd.meshIndex >= (int)full.meshes.size()) {
        return out;
    }

    std::vector<int> chain;
    int cur = meshNodeIdx;
    while (cur >= 0 && (std::size_t)cur < full.nodes.size()) {
        chain.push_back(cur);
        cur = full.nodes[cur].parentIndex;
    }
    std::reverse(chain.begin(), chain.end());

    std::map<int, int> remap;
    out.nodes.reserve(chain.size());
    for (std::size_t c = 0; c < chain.size(); ++c) {
        const int oldIdx = chain[c];
        const GeoArchiveNodeData& src = full.nodes[oldIdx];
        GeoArchiveNodeData nd = src;
        std::map<int, int>::const_iterator pit = remap.find(src.parentIndex);
        nd.parentIndex = (pit != remap.end()) ? pit->second : -1;
        if (oldIdx == meshNodeIdx) {
            nd.isMesh = true;
            nd.meshIndex = 0;
        } else {
            nd.isMesh = false;
            nd.meshIndex = -1;
        }
        remap[oldIdx] = (int)out.nodes.size();
        out.nodes.push_back(nd);
    }

    const GeoArchiveMeshData& mdSrc = full.meshes[meshNd.meshIndex];
    GeoArchiveMeshData mdOut = mdSrc;
    mdOut.materialIndex = -1;
    if (mdSrc.materialIndex >= 0 &&
        mdSrc.materialIndex < (int)full.materials.size()) {
        out.materials.push_back(full.materials[mdSrc.materialIndex]);
        mdOut.materialIndex = 0;
    }
    out.meshes.push_back(mdOut);

    out.rootMatrix = full.rootMatrix;
    out.reverseWinding = full.reverseWinding;
    out.ok = true;
    return out;
}

} // anonymous namespace

void
ReadGeo::importUsdSceneObjects(bool wantCameras)
{
    AppInstancePtr app = getApp();
    NodePtr thisNode = getNode();
    if (!app || !thisNode) {
        return;
    }
    KnobFilePtr fp = _imp->filePath.lock();
    const std::string filePath = fp ? fp->getValue() : std::string();
    if (filePath.empty()) {
        setPersistentMessage(eMessageTypeError,
            "Import Cameras/Lights: no USD file selected on the node.");
        return;
    }
    if (!rgIsUsdPath(filePath)) {
        setPersistentMessage(eMessageTypeError,
            "Import Cameras/Lights: the selected file is not a USD file "
            "(.usd/.usda/.usdc/.usdz).");
        return;
    }

    std::vector<GeoArchiveCameraData> cameras;
    std::vector<GeoArchiveLightData> lights;
    std::string err;
    bool listed = false;
    if (usdOpenUsdHelperEnabled()) {
        listed = listUsdSceneObjectsViaHelper(filePath, &cameras, &lights, err);
        if (!listed && std::getenv("NATRON_DEBUG_GEOIO")) {
            std::fprintf(stderr, "[GEOIO] Import Cameras/Lights: OpenUSD helper "
                                 "unavailable, falling back to tinyusdz: %s\n",
                         err.c_str());
        }
    }
    if (!listed) {
        cameras.clear();
        lights.clear();
        listed = listUsdSceneObjects(filePath, &cameras, &lights, err);
    }
    if (!listed) {
        setPersistentMessage(eMessageTypeError,
            std::string("Import Cameras/Lights: ") + err);
        return;
    }

    const std::size_t count = wantCameras ? cameras.size() : lights.size();
    if (count == 0) {
        // Not an error (a file legitimately may carry none) — surface it
        // non-modally via the node's info line.
        if (KnobStringPtr infoK = _imp->info.lock()) {
            const std::string cur = infoK->getValue();
            infoK->setValue(cur + (wantCameras ? " | no cameras" : " | no lights"));
        }
        return;
    }

    NodeCollectionPtr grp = thisNode->getGroup();
    double px = 0.0, py = 0.0;
    thisNode->getPosition(&px, &py);
    double pw = 0.0, ph = 0.0;
    thisNode->getSize(&pw, &ph);
    if (pw <= 0) pw = 200;
    if (ph <= 0) ph = 100;

    // Place the cluster JUST BELOW the ReadGeo (close to it, not far down the
    // graph), pushing down only until the approximate cluster rectangle no
    // longer overlaps an existing node rectangle.
    const double camColX = px - 240.0;
    const double lightColX = px - 240.0;
    const double stepY = 120.0;
    const double nodeW = 200.0, nodeH = 90.0;
    // 8 inputs per container, 7 leaves + 1 reserved child slot.
    const int topHold = 7;
    const bool hasGroups = (int)count > topHold;
    // No overflow containers: one horizontal row keeps the cluster tight and
    // the green Scene3D output at the upper-right. Once Group3D containers are
    // needed, keep a slim top band for their chain so edges do not cross the
    // leaves. Larger imports pick a balanced grid so the backdrop stays wide
    // rather than tall.
    int rowsPerCol = (int)std::ceil(std::sqrt((double)count / 2.0));
    if (rowsPerCol < 1) rowsPerCol = 1;
    if (rowsPerCol > (int)count) rowsPerCol = (int)count;
    const int gridCols = ((int)count + rowsPerCol - 1) / rowsPerCol;
    const int rowsUsed = std::min((int)count, rowsPerCol);
    const double leafTop = hasGroups ? 120.0 : 0.0;
    const int gCount = hasGroups ? (((int)count - topHold) + 6) / 7 : 0;
    const double colSpan = 240.0 * (double)(gridCols > 1 ? gridCols - 1 : 0);
    const double leafLeft = camColX - colSpan;
    const double groupLeft = (gCount > 0)
                             ? (px - 320.0 - 300.0 * (double)(gCount - 1))
                             : leafLeft;
    // Exact cluster extents: leaves grow left, the nested Group3D chain sits
    // in the top row further left, and the Scene3D stays at the upper right.
    const double clusterX0 = std::min(leafLeft, groupLeft);
    const double clusterX1 = px + nodeW;
    const double approxH = leafTop + stepY * (double)(rowsUsed > 0 ? rowsUsed - 1 : 0) + nodeH;
    double startY = py + ph + 200.0;
    {
        struct Rect { double x0, y0, x1, y1; };
        std::vector<Rect> rects;
        const NodesList all = app->getProject()->getNodes();
        for (const NodePtr& n : all) {
            double nx = 0, ny = 0, nw = 0, nh = 0;
            n->getPosition(&nx, &ny);
            n->getSize(&nw, &nh);
            if (nw <= 0) nw = 200;
            if (nh <= 0) nh = 100;
            rects.push_back(Rect{ nx, ny, nx + nw, ny + nh });
        }
        for (int tries = 0; tries < 40; ++tries) {
            const double x0 = clusterX0 - 20.0;
            const double x1 = clusterX1 + 20.0;
            const double y0 = startY - 40.0;
            const double y1 = startY + approxH;
            bool hit = false;
            for (std::size_t r = 0; r < rects.size(); ++r) {
                const Rect& b = rects[r];
                if (!(x1 <= b.x0 || x0 >= b.x1 || y1 <= b.y0 || y0 >= b.y1)) {
                    hit = true;
                    break;
                }
            }
            if (!hit) break;
            startY += 220.0;
        }
    }
    const double sceneX = px;
    const double sceneY = startY;

    // SELF-CONTAINED import: every click creates a NEW Scene3D + Backdrop that
    // holds only the freshly imported objects (the ReadGeo stays separate; the
    // Scene3D is the clear OUTPUT endpoint). We never reuse or tap into an
    // existing scene, so importing cameras cannot disturb a lights import.
    const std::string sceneBase = std::string("USD_Scene_") + thisNode->getLabel();
    int maxSceneN = 0;
    {
        const NodesList nodes = app->getProject()->getNodes();
        for (const NodePtr& n : nodes) {
            const std::string lbl = n->getLabel();
            if (lbl.size() > sceneBase.size() + 1 &&
                lbl.compare(0, sceneBase.size(), sceneBase) == 0 &&
                lbl[sceneBase.size()] == '_') {
                const int v = std::atoi(lbl.c_str() + sceneBase.size() + 1);
                if (v > maxSceneN && v < 100000) maxSceneN = v;
            }
        }
    }
    const int sceneN = maxSceneN + 1;
    const std::string sceneTag = sceneBase + "_" + std::to_string(sceneN);

    CreateNodeArgs sArgs(PLUGINID_NATRON_SCENE3D, grp);
    sArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    sArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
    sArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    sArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, sceneTag);
    NodePtr scene = app->createNode(sArgs);
    if (!scene) {
        setPersistentMessage(eMessageTypeError,
            "Import Cameras/Lights: failed to create the Scene3D node.");
        return;
    }
    scene->setLabel(sceneTag + "  [OUTPUT]");
    scene->setColor(0.55, 1.0, 0.55);
    scene->setPosition(sceneX, sceneY);

    EffectInstancePtr sceneEffect = scene->getEffectInstance();
    const int maxInputs = sceneEffect ? sceneEffect->getNInputs() : 0;
    if (maxInputs < 2) {
        setPersistentMessage(eMessageTypeError,
            "Import Cameras/Lights: the Scene3D has no usable inputs.");
        return;
    }

    // Only the freshly created cameras/lights go into this scene: the Scene3D
    // is a clear OUTPUT endpoint (like Re-build Materials). The ReadGeo is
    // intentionally NOT wired in - the user connects it downstream if needed.
    std::vector<NodePtr> created;

    if (wantCameras) {
        for (std::size_t i = 0; i < cameras.size(); ++i) {
            const GeoArchiveCameraData& c = cameras[i];
            CreateNodeArgs cArgs(PLUGINID_NATRON_CAMERA3DNODE, grp);
            cArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            cArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
            cArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            NodePtr cam = app->createNode(cArgs);
            if (!cam) {
                setPersistentMessage(eMessageTypeError,
                    "Import Cameras: failed to create a Camera3D node.");
                break;
            }
            cam->setLabel(c.name.empty() ? ("USD_Camera_" + std::to_string(i + 1))
                                         : c.name);
            double tx, ty, tz, rx, ry, rz;
            rgWorldToTRS(c.world, tx, ty, tz, rx, ry, rz);
            rgSetDouble(cam, "translateX", tx);
            rgSetDouble(cam, "translateY", ty);
            rgSetDouble(cam, "translateZ", tz);
            rgSetDouble(cam, "rotateX", rx);
            rgSetDouble(cam, "rotateY", ry);
            rgSetDouble(cam, "rotateZ", rz);
            rgSetDouble(cam, "focalLength", c.focalLength);
            rgSetDouble(cam, "hAperture", c.hAperture);
            rgSetDouble(cam, "vAperture", c.vAperture);
            rgSetDouble(cam, "lensShiftX", c.shiftX);
            rgSetDouble(cam, "lensShiftY", c.shiftY);
            rgSetChoice(cam, "sensorFit", c.sensorFit);
            rgSetDouble(cam, "nearClip", c.nearClip);
            rgSetDouble(cam, "farClip", c.farClip);
            rgSetChoice(cam, "projectionType", c.orthographic ? 1 : 0);
            // Cameras sit lower-left of the ReadGeo, packed in a grid.
            const int gcol = (int)i / rowsPerCol;
            const int grow = (int)i % rowsPerCol;
            cam->setPosition(camColX - 240.0 * (double)gcol,
                             startY + leafTop + stepY * (double)grow);
            created.push_back(cam);
        }
    } else {
        for (std::size_t i = 0; i < lights.size(); ++i) {
            const GeoArchiveLightData& l = lights[i];
            CreateNodeArgs lArgs(PLUGINID_NATRON_LIGHT3D, grp);
            lArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            lArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
            lArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            NodePtr light = app->createNode(lArgs);
            if (!light) {
                setPersistentMessage(eMessageTypeError,
                    "Import Lights: failed to create a Light3D node.");
                break;
            }
            light->setLabel(l.name.empty() ? ("USD_Light_" + std::to_string(i + 1))
                                           : l.name);
            double tx, ty, tz, rx, ry, rz;
            rgWorldToTRS(l.world, tx, ty, tz, rx, ry, rz);
            rgSetDouble(light, "translateX", tx);
            rgSetDouble(light, "translateY", ty);
            rgSetDouble(light, "translateZ", tz);
            rgSetDouble(light, "rotateX", rx);
            rgSetDouble(light, "rotateY", ry);
            rgSetDouble(light, "rotateZ", rz);
            rgSetChoice(light, "lightType", l.kind);
            rgSetColor(light, "lightColor", l.color[0], l.color[1], l.color[2]);
            rgSetDouble(light, "intensity", l.intensity);
            rgSetDouble(light, "exposure", l.exposure);
            // Emitter radius (Point/Spot soft shadows); imported USD
            // SphereLight/DiskLight/CylinderLight carry their authored radius.
            rgSetDouble(light, "radius", l.radius);
            // UsdLux DomeLight HDRI (inputs:texture:file) -> Light3D's
            // Environment Map knob. Cycles already renders this knob as the
            // scene background + dome illumination.
            if (!l.textureFile.empty()) {
                rgSetFile(light, "environmentMap", l.textureFile);
                // Blender's USD exporter writes the world strength as 0 when
                // the environment is only a placeholder; a textured dome with
                // intensity 0 would otherwise import dark. Give it the Light3D
                // default so the HDRI is visible (the user can lower it).
                if (l.kind == GEO_ARCHIVE_LIGHT_DOME && l.intensity <= 0.0) {
                    rgSetDouble(light, "intensity", 1.0);
                }
            }
            if (l.kind == GEO_ARCHIVE_LIGHT_AREA) {
                rgSetDouble(light, "areaSizeU", l.width);
                rgSetDouble(light, "areaSizeV", l.height);
            } else if (l.kind == GEO_ARCHIVE_LIGHT_DISTANT ||
                       l.kind == GEO_ARCHIVE_LIGHT_SPOT) {
                rgSetDouble(light, "spotAngle", l.angle);
            }
            // Lights sit lower-left of the ReadGeo, packed in a grid, so the
            // green Scene3D output stays at the upper-right of the Backdrop.
            const int gcol = (int)i / rowsPerCol;
            const int grow = (int)i % rowsPerCol;
            light->setPosition(lightColX - 240.0 * (double)gcol,
                               startY + leafTop + stepY * (double)grow);
            created.push_back(light);
        }
    }

    // Lay the leaves out over the tagged Scene3D and (as needed) nested
    // Group3D nodes, so any number of cameras/lights stay reachable.
    std::vector<NodePtr> layoutGroups;
    rgRelayoutSceneTree(app, grp, scene, created, maxInputs, sceneX, sceneY,
                        &layoutGroups);

    // Wrap the whole imported cluster (tagged scene + nested Group3D
    // containers + the cam/light nodes) in a Backdrop so it reads as one
    // unit and is easy to move. Reuse it on repeat imports.
    NodePtr backdropNode;
    {
        const std::string bdLabel = std::string("USD_Import_") +
                                    thisNode->getLabel() + "_" +
                                    std::to_string(sceneN);
        // Analytic bbox from the KNOWN placement formulas (do not read live
        // positions: those are GUI/zoom dependent). Node sizes ARE read when
        // the GUI exists so the box hugs the content; headless falls back to
        // the conservative layout constants.
        double sceneW = nodeW, sceneH = nodeH;
        scene->getSize(&sceneW, &sceneH);
        if (sceneW <= 0) sceneW = nodeW;
        if (sceneH <= 0) sceneH = nodeH;
        double leafH = nodeH;
        if (!created.empty()) {
            double lw = 0, lh = 0;
            created.front()->getSize(&lw, &lh);
            if (lh > 0) leafH = lh;
        }
        const double contentBottom = std::max(sceneH, leafTop + stepY * (double)(rowsUsed > 0 ? rowsUsed - 1 : 0) + leafH);
        const double y0 = startY;
        const double bdX1 = px + sceneW;

        const double pad = 40.0;
        const double bdX = clusterX0 - pad;
        const double bdY = y0 - pad - 40.0;   // leave room for the title
        const double bdW = (bdX1 - clusterX0) + 2.0 * pad;
        const double bdH = contentBottom + 2.0 * pad + 40.0;

        CreateNodeArgs bArgs(PLUGINID_NATRON_BACKDROP, grp);
        bArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        bArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
        bArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        bArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, bdLabel);
        NodePtr bd = app->createNode(bArgs);
        if (bd) {
            backdropNode = bd;
            bd->setLabel(bdLabel);
            bd->setPosition(bdX, bdY);
            bd->setSize(bdW, bdH);
            KnobIPtr lk = bd->getKnobByName("label");
            if (!lk) lk = bd->getKnobByName("Label");
            if (KnobStringPtr l = std::dynamic_pointer_cast<KnobString>(lk)) {
                l->setValue(std::string("Imported USD Cameras/Lights (") +
                            thisNode->getLabel() + ")");
            }
        }
    }

    // Leave the imported nodes + their Backdrop selected in the node graph so
    // the user immediately sees what the click produced. Headless: no-op.
    NodesList selection;
    for (std::size_t i = 0; i < created.size(); ++i) {
        selection.push_back(created[i]);
    }
    for (std::size_t i = 0; i < layoutGroups.size(); ++i) {
        selection.push_back(layoutGroups[i]);
    }
    selection.push_back(scene);
    if (backdropNode) {
        selection.push_back(backdropNode);
    }
    app->selectNodesInNodeGraph(selection);
}

bool
ReadGeo::adoptSharedArchivePart(const GeoArchiveResult& partArchive,
                                const std::string& filePath)
{
    std::unique_lock<std::mutex> lk(_meshMutex);
    if (partArchive.nodes.empty() || partArchive.meshes.empty()) {
        return false;
    }

    _lastMeshData.reset();
    _imp->sceneLoaded = false;
    _imp->meshEntries.clear();
    _imp->partLabels.clear();
    _imp->builtCache.clear();
    _imp->mergedMaterialList.clear();
    _imp->mergedMaterialAdapters.clear();
    _imp->seq = GeoSequenceInfo();
    _imp->frameCache.clear();
    _imp->visible.clear();
    _imp->entryMaterials.clear();
    _imp->meshMaterials.clear();
    _imp->seqRt.clear();
    _imp->abcEntries.clear();
    _imp->abcVisible.clear();
    _imp->abcSeqRt.clear();
    _imp->abcLoaded = false;
    _imp->rt.clear();

    // Install the shared, already-parsed part view (no file read, no stage:
    // rebuilt parts are rest-pose/static).
    _imp->rt.data = partArchive;
    _imp->rt.isUsd = true;
    _imp->rt.isFbx = false;
    _imp->rt.usdStage = NULL;
    _imp->rt.fbxScene = NULL;
    _imp->rt.hasAnimation = false;
    _imp->rt.animTimeBegin = 0.0;
    _imp->rt.animTimeEnd = 0.0;
    _imp->rt.bakeMeshWorld = false;

    for (int i = 0; i < (int)_imp->rt.data.nodes.size(); ++i) {
        if (_imp->rt.data.nodes[i].isMesh) _imp->meshEntries.push_back(i);
    }
    if (_imp->meshEntries.empty()) {
        return false;
    }

    _imp->partLabels.push_back(std::string("All parts (merged)"));
    for (std::size_t i = 0; i < _imp->meshEntries.size(); ++i) {
        _imp->partLabels.push_back(_imp->rt.data.nodes[_imp->meshEntries[i]].fullPath);
    }

    // Configure knobs with the re-entrancy guard ON: these writes must not hit
    // knobChanged's reload paths (a reload would re-parse the file and defeat
    // the whole shared-parse strategy).
    _imp->isLoading = true;
    {
        // Show the source file on the node so it is self-describing (a Reload
        // then re-reads that file normally). Writes are guarded by isLoading
        // so they do NOT trigger a per-node re-parse here.
        if (KnobFilePtr fk = _imp->filePath.lock()) {
            fk->setValue(filePath);
        }
        KnobChoicePtr objKnob = _imp->objectPath.lock();
        if (objKnob) {
            std::vector<ChoiceOption> entries;
            for (std::size_t i = 0; i < _imp->partLabels.size(); ++i) {
                entries.push_back(ChoiceOption(_imp->partLabels[i], "", ""));
            }
            objKnob->populateChoices(entries);
            objKnob->setValue((_imp->partLabels.size() > 1) ? 1 : 0);
        }
        if (KnobBoolPtr bk = _imp->bakeTransforms.lock()) {
            bk->setValue(true);
        }
        if (KnobBoolPtr rk = _imp->reverseNormals.lock()) {
            rk->setValue(_imp->rt.data.reverseWinding);
        }
        if (KnobBoolPtr mk = _imp->useFileMorphWeights.lock()) {
            mk->setValue(false);
        }
    }
    _imp->isLoading = false;

    _imp->sceneLoaded = true;

    // Build the part's baked mesh so the node draws immediately.
    MeshDataPtr mesh = buildSceneMesh(1.0);

    // Mirror the part's file material onto the node knobs.
    const int chosenIdx = (_imp->partLabels.size() > 1) ? 1 : 0;
    const int entryIdx = chosenIdx > 0 ? chosenIdx - 1 : 0;
    const GeoArchiveNodeData& nd =
        _imp->rt.data.nodes[_imp->meshEntries[entryIdx]];
    const GeoArchiveMeshData& md = _imp->rt.data.meshes[nd.meshIndex];
    if (md.materialIndex >= 0 &&
        md.materialIndex < (int)_imp->rt.data.materials.size() &&
        _imp->rt.data.materials[md.materialIndex].present) {
        applyImportedMaterialKnobs(_imp->rt.data.materials[md.materialIndex]);
    } else {
        resetMaterialKnobs();
    }

    _imp->loadedFilePath = filePath;
    _imp->loadedObjectPath = _imp->partLabels[chosenIdx];

    if (KnobStringPtr infoK = _imp->info.lock()) {
        // Format label from the source path (the runtime uses the null-stage
        // USD evaluator purely to serve the static rest pose for any format).
        std::string ext;
        const std::size_t dot = filePath.find_last_of('.');
        if (dot != std::string::npos) {
            ext = filePath.substr(dot);
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
        }
        const char* fmt = (ext == ".usd" || ext == ".usda" || ext == ".usdc" ||
                           ext == ".usdz") ? "USD"
                          : (ext == ".fbx" ? "FBX" : "glTF");
        std::ostringstream ss;
        ss << "1 parts, " << (mesh ? mesh->numVertices : 0) << " verts, "
           << (mesh ? mesh->numFaces : 0) << " faces | " << fmt;
        if (mesh && mesh->hasUVs) {
            ss << " | UVs";
        }
        infoK->setValue(ss.str());
    }

    clearPersistentMessage(false);
    return true;
}

// --- Re-build Materials (multi-emit) -----------------------------------------
// Standalone ReadGeo + Material3D node set under Group3D, replicating this
// node's archive-mode output; the port of ReadGeoArchive::rebuildMaterialsSet
// (same layout, naming and semantics — only the mutex differs).

void
ReadGeo::rebuildMaterialsSet()
{
    AppInstancePtr app = getApp();
    NodePtr thisNode = getNode();
    if (!app || !thisNode) {
        return;
    }
    if (_imp->rebuildBusy) {
        return;
    }

    KnobFilePtr fp = _imp->filePath.lock();
    const std::string filePath = fp ? fp->getValue() : std::string();

    // Snapshot the visible mesh entries + their file materials under the
    // lock. objectPathIdx = the part's 1-based rank among ALL mesh entries of
    // the file (ReadGeo's Object dropdown counts the unfiltered file).
    struct RebuildPart
    {
        std::string path;
        int objectPathIdx;
        bool hasMaterial;
        GeoImportMaterial material; // read only when hasMaterial
        // Self-contained minimal archive for just this mesh part (its
        // ancestor chain + that one mesh, SHARING the MeshDataPtr). The copy
        // nodes adopt this instead of re-parsing the file — the whole point of
        // the "share one parsed USD" rebuild: one parse, N cheap part views.
        GeoArchiveResult archive;
    };
    std::vector<RebuildPart> parts;
    {
        std::lock_guard<std::mutex> lk(_meshMutex);
        if (_imp->loadedFilePath.empty() || filePath.empty() || _imp->rt.data.nodes.empty()) {
            setPersistentMessage(eMessageTypeError,
                "Re-build Materials: no file loaded on the node.");
            return;
        }
        std::vector<char> visFlag(_imp->rt.data.nodes.size(), 0);
        for (std::size_t v = 0; v < _imp->visible.size(); ++v) {
            if (_imp->visible[v] >= 0 && _imp->visible[v] < (int)visFlag.size()) {
                visFlag[_imp->visible[v]] = 1;
            }
        }
        int meshRank = 0;
        for (std::size_t i = 0; i < _imp->rt.data.nodes.size(); ++i) {
            const GeoArchiveNodeData& nd = _imp->rt.data.nodes[i];
            if (!nd.isMesh) continue;
            ++meshRank;
            if (!visFlag[i]) continue;
            RebuildPart p;
            p.path = nd.fullPath;
            p.objectPathIdx = meshRank;
            p.hasMaterial = false;
            if (nd.meshIndex >= 0 && nd.meshIndex < (int)_imp->rt.data.meshes.size()) {
                const GeoArchiveMeshData& md = _imp->rt.data.meshes[nd.meshIndex];
                if (md.materialIndex >= 0 &&
                    md.materialIndex < (int)_imp->rt.data.materials.size() &&
                    _imp->rt.data.materials[md.materialIndex].present) {
                    p.hasMaterial = true;
                    p.material = _imp->rt.data.materials[md.materialIndex];
                }
            }
            p.archive = rgBuildMinimalPartArchive(_imp->rt.data, (int)i);
            if (p.archive.nodes.empty()) continue;
            parts.push_back(p);
        }
    }
    if (parts.empty()) {
        setPersistentMessage(eMessageTypeError,
            "Re-build Materials: no mesh entries are currently visible "
            "(check Object Filter / Excluded Paths).");
        return;
    }

    NodeCollectionPtr grp = thisNode->getGroup();
    _imp->rebuildBusy = true;
    struct BusyReset
    {
        bool* flag;
        explicit BusyReset(bool* f) : flag(f) {}
        ~BusyReset() { *flag = false; }
    } busyReset(&_imp->rebuildBusy);

    // Root group: assembles the per-part pairs (8 inputs each — more parts
    // nest additional Group3Ds at the root's spare slots). Name:
    // Group3d_RebuiltMaterials_NN — NN counts previous rebuilds in the
    // project (scan existing nodes for the highest suffix).
    std::string rootName = "Group3d_RebuiltMaterials_1";
    {
        static const std::string prefix = "Group3d_RebuiltMaterials";
        int maxN = 0;
        NodesList nodes = app->getProject()->getNodes();
        for (const NodePtr& n : nodes) {
            const std::string lbl = n->getLabel();
            if (lbl.compare(0, prefix.size(), prefix) != 0) continue;
            const std::string rem = lbl.substr(prefix.size());
            if (!rem.empty() && rem[0] == '_') {
                const int v = std::atoi(rem.c_str() + 1);
                if (v > maxN && v < 100000) maxN = v;
            }
        }
        rootName = prefix + "_" + std::to_string(maxN + 1);
    }

    // --- Free-area layout + Backdrop ----------------------------------------
    // Never drop the generated tree on top of existing nodes: compute the
    // existing graph bounds and lay the rebuild tree in the empty region to
    // their LEFT and BELOW, then wrap it in a Backdrop. Parts are packed in a
    // 16-row grid so a large rebuild stays a compact block instead of one
    // 100k-px column.
    double minX = 0.0, maxY = 0.0;
    bool haveBounds = false;
    {
        const NodesList nodes = app->getProject()->getNodes();
        for (const NodePtr& n : nodes) {
            double nx = 0, ny = 0, nw = 0, nh = 0;
            n->getPosition(&nx, &ny);
            n->getSize(&nw, &nh);
            if (nw <= 0) nw = 220;
            if (nh <= 0) nh = 150;
            if (!haveBounds) {
                minX = nx;
                maxY = ny + nh;
                haveBounds = true;
            } else {
                minX = std::min(minX, nx);
                maxY = std::max(maxY, ny + nh);
            }
        }
    }
    double thisPx = 0, thisPy = 0;
    thisNode->getPosition(&thisPx, &thisPy);
    if (!haveBounds) { minX = thisPx; maxY = thisPy; }

    const int nParts = (int)parts.size();
    const int rowsPerCol = 16;
    const int gridCols = (nParts + rowsPerCol - 1) / rowsPerCol;
    const double colW = 360.0;
    const double gridRowH = 160.0;
    const double treeW = (double)gridCols * colW + 1100.0;
    const double ox = minX - treeW - 400.0;         // empty: left of everything
    const double oy = maxY + 400.0;                 // empty: below everything
    const double rootGroupX = ox + (double)gridCols * colW + 320.0;
    // Each container keeps 7 leaves + 1 child slot, so groups ~= ceil(N/7).
    const int subEstimate = (nParts + 6) / 7;
    const double blockH = std::max((double)std::min(nParts, rowsPerCol) * gridRowH,
                                   (double)subEstimate * 170.0);

    // Backdrop first so it sits behind the tree in the node graph.
    NodePtr backdropNode;
    {
        CreateNodeArgs bArgs(PLUGINID_NATRON_BACKDROP, grp);
        bArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        bArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
        bArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        NodePtr backdrop = app->createNode(bArgs);
        if (backdrop) {
            backdropNode = backdrop;
            const double bx = ox - 90.0;
            const double by = oy - 170.0;
            backdrop->setLabel("Re-built Materials");
            backdrop->setPosition(bx, by);
            backdrop->setSize((rootGroupX + 720.0) - bx, blockH + 320.0);
            KnobIPtr lk = backdrop->getKnobByName("label");
            if (!lk) lk = backdrop->getKnobByName("Label");
            if (KnobStringPtr l = std::dynamic_pointer_cast<KnobString>(lk)) {
                l->setValue("<b>Re-built Materials: " + rootName + "</b>");
            }
        }
    }

    CreateNodeArgs gArgs(PLUGINID_NATRON_GROUP3D, grp);
    gArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    gArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
    gArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    gArgs.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, rootName);
    NodePtr rootGroup = app->createNode(gArgs);
    if (!rootGroup) {
        setPersistentMessage(eMessageTypeError,
            "Re-build Materials: failed to create the Group3D node.");
        return;
    }
    // Make the final output node obvious: light-green colour + explicit label.
    // This is the node to connect downstream (Scene3D / Cycles / ScanlineRender).
    rootGroup->setLabel(rootName + "  [OUTPUT]");
    rootGroup->setColor(0.55, 1.0, 0.55);

    // Mirror this node's user TRS onto the group (Uniform Scale folds into
    // the per-axis scales; Group3D has no uniform-scale knob).
    {
        KnobBoolPtr enable = std::dynamic_pointer_cast<KnobBool>(
            rootGroup->getKnobByName("enableTransform"));
        static const char* trsNames[9] = { "translateX", "translateY", "translateZ",
                                           "rotateX", "rotateY", "rotateZ",
                                           "scaleX", "scaleY", "scaleZ" };
        double trsVals[9] = { 0, 0, 0, 0, 0, 0, 1, 1, 1 };
        double uniformScale = 1.0;
        bool anyNonDefault = false;
        for (int i = 0; i < 9; ++i) {
            KnobIPtr k = thisNode->getKnobByName(trsNames[i]);
            KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k);
            if (d) {
                trsVals[i] = d->getValue();
                if (i < 6 && trsVals[i] != 0.0) anyNonDefault = true;
            }
        }
        {
            KnobIPtr k = thisNode->getKnobByName("uniformScale");
            KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k);
            if (d) {
                uniformScale = d->getValue();
                if (uniformScale != 1.0) anyNonDefault = true;
            }
        }
        if (enable) {
            enable->setValue(anyNonDefault);
        }
        if (anyNonDefault) {
            for (int i = 0; i < 9; ++i) {
                KnobIPtr k = rootGroup->getKnobByName(trsNames[i]);
                KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k);
                if (d) {
                    d->setValue(trsVals[i]);
                }
            }
            for (int i = 6; i < 9; ++i) {
                KnobIPtr k = rootGroup->getKnobByName(trsNames[i]);
                KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(k);
                if (d) {
                    d->setValue(trsVals[i] * uniformScale);
                }
            }
        }
    }

    // Grid layout inside the empty block (origin ox,oy computed above).
    const int kGroupInputs = 8;
    NodePtr curGroup = rootGroup;
    int curSlot = 0;
    int subCount = 0;
    NodesList selection;
    selection.push_back(rootGroup);
    if (backdropNode) {
        selection.push_back(backdropNode);
    }

    // Progress + cancellation over the (potentially huge) part list. One
    // parse happened at load time; each iteration only creates nodes and
    // adopts a lightweight part view, so a 782-part Classroom USD no longer
    // re-parses 782 times (that was the freeze/OOM).
    app->progressStart(thisNode, tr("Re-building materials...").toStdString(),
                       "readgeo_rebuild_materials", true);
    bool canceled = false;

    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (!app->progressUpdate(thisNode,
                                 (double)i / (double)parts.size())) {
            canceled = true;
            break;
        }
        const RebuildPart& part = parts[i];
        // Reserve the last input of every container for a nested child so the
        // tree keeps growing instead of orphaning parts past the root's 8
        // slots. (The old code filled all 8 slots then tried to connect the
        // child into an occupied slot: connectInput refused, so every part
        // after the first 64 was silently dropped from the OUTPUT group -
        // exactly the incomplete Re-build render with the source disabled.)
        const int remaining = (int)(parts.size() - i);
        if (curSlot == kGroupInputs - 1 && remaining > 1) {
            CreateNodeArgs sArgs(PLUGINID_NATRON_GROUP3D, grp);
            sArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            sArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
            sArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            NodePtr sub = app->createNode(sArgs);
            if (!sub) {
                app->progressEnd(thisNode);
                setPersistentMessage(eMessageTypeError,
                    "Re-build Materials: failed to create a sub-Group3D.");
                return;
            }
            sub->setLabel(rootName);
            // Only the root group draws the bounding box (parity with the
            // archive's single box); nested sub-groups stay unboxed.
            if (KnobIPtr sbk = sub->getKnobByName("showBBox")) {
                if (KnobBoolPtr sb = std::dynamic_pointer_cast<KnobBool>(sbk)) {
                    sb->setValue(false);
                }
            }
            curGroup->connectInput(sub, curSlot);
            sub->setPosition(rootGroupX, oy + (double)subCount * 170.0);
            ++subCount;
            curGroup = sub;
            curSlot = 0;
            selection.push_back(sub);
        }

        // Per-part ReadGeo: seed it from the SHARED parse — NO file read.
        // adoptSharedArchivePart installs the minimal part archive, fills the
        // Object dropdown, forces Bake Transforms on, mirrors the file
        // material and builds the mesh, all under its own data lock.
        CreateNodeArgs rArgs(PLUGINID_NATRON_READGEO, grp);
        rArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        rArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
        rArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        NodePtr geo = app->createNode(rArgs);
        if (!geo) {
            app->progressEnd(thisNode);
            setPersistentMessage(eMessageTypeError,
                "Re-build Materials: failed to create the ReadGeo node for '" + part.path + "'.");
            return;
        }
        geo->setLabel(part.path.empty()
                          ? ("part_" + std::to_string(i + 1))
                          : part.path);
        {
            EffectInstancePtr ei = geo->getEffectInstance();
            ReadGeo* rg = dynamic_cast<ReadGeo*>(ei.get());
            if (!rg || !rg->adoptSharedArchivePart(part.archive, filePath)) {
                app->progressEnd(thisNode);
                setPersistentMessage(eMessageTypeError,
                    "Re-build Materials: failed to seed the ReadGeo node for '" +
                    part.path + "'.");
                return;
            }
        }

        // Material3D carrying the part's file material.
        NodePtr mat;
        if (part.hasMaterial) {
            CreateNodeArgs mArgs(PLUGINID_NATRON_MATERIAL3D, grp);
            mArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            mArgs.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, true);
            mArgs.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            mat = app->createNode(mArgs);
            if (!mat) {
                app->progressEnd(thisNode);
                setPersistentMessage(eMessageTypeError,
                    "Re-build Materials: failed to create the Material3D node for '" + part.path + "'.");
                return;
            }
            mat->setLabel(part.path.empty()
                              ? ("part_" + std::to_string(i + 1) + "_mat")
                              : (part.path + "_mat"));
            setRebuildMaterialKnobs(mat, part.material);
        }

        // Wire: material feeds the part's Material input; part feeds group.
        if (mat) {
            geo->connectInput(mat, 0);
        }
        curGroup->connectInput(geo, curSlot++);
        selection.push_back(geo);
        if (mat) {
            selection.push_back(mat);
        }

        // Bake Transforms is forced ON inside adoptSharedArchivePart (the
        // baked path is the consumer-verified one, pixel-identical to the
        // archive output).
        {
            const int col = (int)i / rowsPerCol;
            const int row = (int)i % rowsPerCol;
            const double gx = ox + (double)col * colW;
            const double gy = oy + (double)row * gridRowH;
            if (mat) {
                mat->setPosition(gx, gy);
            }
            geo->setPosition(gx + 150.0, gy);
        }
    }

    app->progressEnd(thisNode);
    if (canceled) {
        setPersistentMessage(eMessageTypeWarning,
            "Re-build Materials: canceled — the nodes created so far were kept.");
    }

    rootGroup->setPosition(rootGroupX, oy);

    // Leave the rebuilt tree + its Backdrop selected so the user immediately
    // sees the result (headless: no-op).
    app->selectNodesInNodeGraph(selection);

    // No info PersistentMessage here: in the GUI an info PersistentMessage
    // pops a modal OK dialog after every rebuild (wedges scripted/bridge
    // sessions). Error paths above still report via setPersistentMessage.
}

void
ReadGeo::onKnobsAboutToBeLoaded(const NodeSerializationPtr& serialization)
{
    // Project load: dynamic morphW<i> knobs must exist BEFORE loadKnobs so
    // the saved values + keyframes match by name. The saved `morphNames`
    // string (a persistent knob created in initializeKnobs, so its own value
    // restores normally) carries the ordered target list; rebuild the knobs
    // from it without touching values (loadKnobs restores them right after).
    if (!serialization) {
        return;
    }
    std::string saved;
    const std::list<KnobSerializationPtr>& serializations = serialization->getKnobsValues();
    for (std::list<KnobSerializationPtr>::const_iterator it = serializations.begin();
         it != serializations.end(); ++it) {
        if ((*it)->getKnob()->getName() == "morphNames") {
            KnobStringBase* isString = dynamic_cast<KnobStringBase*>((*it)->getKnob().get());
            if (isString) {
                saved = isString->getValue();
            }
            break;
        }
    }
    if (saved.empty()) {
        return;
    }
    std::vector<GeoMorphTargetRef> targets;
    if (!geoArchiveDecodeMorphList(saved, &targets) || targets.empty()) {
        return;
    }

    // Create the knobs from the saved list only (no runtime needed). The
    // parallel vectors must be filled too — buildSceneMesh maps knob i ->
    // (setId, targetIdx) through them.
    KnobPagePtr page = _imp->filePage.lock();
    _imp->morphWeightKnobs.clear();
    _imp->morphKnobSetIds.clear();
    _imp->morphKnobTargetIdx.clear();
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const std::string label = targets[i].label.empty()
            ? ("Morph " + std::to_string(i + 1)) : targets[i].label;
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(this, tr(label.c_str()));
        k->setName("morphW" + std::to_string(i));
        k->setDefaultValue(targets[i].restWeight);
        k->setAnimationEnabled(true);
        k->setMinimum(0.0);
        k->setMaximum(1.0);
        k->setDisplayMinimum(0.0);
        k->setDisplayMaximum(1.0);
        if (page) page->addKnob(k);
        _imp->morphWeightKnobs.push_back(k);
        _imp->morphKnobSetIds.push_back(targets[i].setId);
        _imp->morphKnobTargetIdx.push_back(targets[i].targetIdx);
    }
    // No recreateKnobs here: on a project load the panel builds after the
    // values are in (or refreshes in onKnobsLoaded's load path).
}

// ---------------------------------------------------------------------------
// Mesh data access
// ---------------------------------------------------------------------------

// One built sequence frame (caller holds _meshMutex): the timeline frame is
// renumbered so the sequence's FIRST file shows at frame 1 (GeoSequenceInfo::
// evalFrame — parity with a single animated file's first sample); frameOffset
// shifts the mapping (positive = earlier file). Frozen evaluation substitutes
// the frozen frame, out-of-range/gap times hold at the nearest present file.
// Built meshes are served from the bounded LRU; misses parse + build the
// frame file through the format dispatch.
MeshDataPtr
ReadGeo::getMeshDataAtSeqFrame(double time) const
{
    double tEff = time;
    if (_imp->freezeAtFrame.lock() && _imp->freezeAtFrame.lock()->getValue()) {
        tEff = (double)(_imp->freezeFrame.lock()
                            ? _imp->freezeFrame.lock()->getValue() : 1);
    }
    int frame = (int)std::floor(tEff < 0.0 ? 0.0 : tEff);
    {
        KnobIntPtr fo = _imp->frameOffset.lock();
        frame = _imp->seq.evalFrame(frame, fo ? fo->getValue() : 0);
    }

    std::shared_ptr<MeshData> cached = _imp->frameCache.get(frame);
    if (cached) {
        return MeshDataPtr(new MeshData(*cached));   // G1 copy-on-read
    }

    std::string err;
    MeshDataPtr mesh;
    if (_imp->seq.extension == ".obj") {
        mesh = MeshDataPtr(new MeshData);
        if (!buildObjSeqFrame(frame, mesh.get(), &err)) {
            mesh.reset();
        }
    } else if (_imp->seq.extension == ".abc") {
        mesh = MeshDataPtr(new MeshData);
        if (!buildAbcSeqFrame(frame, mesh.get(), &err)) {
            mesh.reset();
        }
    } else if (_imp->seq.extension == ".gltf" || _imp->seq.extension == ".glb" ||
               _imp->seq.extension == ".fbx" ||
               _imp->seq.extension == ".usd" || _imp->seq.extension == ".usda" ||
               _imp->seq.extension == ".usdc" || _imp->seq.extension == ".usdz") {
        mesh = buildSceneSeqFrame(frame, &err);
    } else {
        err = "format not handled: " + _imp->seq.extension;
    }

    if (!mesh) {
        NodePtr n(getNode());
        if (n) n->setPersistentMessage(eMessageTypeError,
                                       "Sequence frame " + std::to_string(frame) + ": " + err);
        return MeshDataPtr();
    }
    if (std::getenv("GSEQ_DEBUG")) {
        std::fprintf(stderr, "[GSEQ] built frame %d ext=%s verts=%d faces=%d\n",
                     frame, _imp->seq.extension.c_str(), mesh->numVertices,
                     mesh->numFaces);
        std::fflush(stderr);
    }
    _imp->frameCache.put(frame, mesh);
    return MeshDataPtr(new MeshData(*mesh));
}

MeshDataPtr
ReadGeo::getMeshDataForDisplay(double time) const
{
    // Single-mesh scene formats: hand out the cached built snapshot. It is
    // immutable after insertion, so the viewport/SceneGraph can hold the same
    // pointer across paints (bounds/VBO caches stay warm). getMeshData() keeps
    // its copy-on-read behaviour for consumers that need an isolated snapshot.
    MeshDataPtr out;
    bool singleMulti = false;
    bool loaded = false;
    bool seq = false;
    {
        std::lock_guard<std::mutex> lk(_meshMutex);
        if (_imp) {
            singleMulti = isMultiEmit();
            loaded = _imp->sceneLoaded;
            seq = _imp->seq.isSequence;
        }
        if (_imp && !singleMulti && !seq) {
            if (loaded) out = buildSceneMesh(time);
            if (!out) out = _lastDisplayMesh;
            if (out) _lastDisplayMesh = out;
        }
    }
    if (!out) out = getMeshData(time);
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO] display time=%.3f multi=%d loaded=%d seq=%d verts=%zu faces=%zu\n",
                     time, (int)singleMulti, (int)loaded, (int)seq,
                     out ? out->numVertices : (size_t)0,
                     out ? out->numFaces : (size_t)0);
    }
    return out;
}

MeshDataPtr
ReadGeo::getMeshData(double time) const
{
    // Serialise against a concurrent reload swapping/clearing _lastMeshData.
    std::lock_guard<std::mutex> lk(_meshMutex);

    // Object-hierarchy mode: the geometry lives in the ArchiveProvider
    // accessors; the consumers route there (their MeshProvider branches skip
    // this node when isMultiEmit() is true).
    if (_imp && isMultiEmit()) {
        return MeshDataPtr();
    }

    // File-sequence mode: every frame comes from its own
    // file — nothing can ride the single-file machinery below.
    if (_imp && _imp->seq.isSequence) {
        return getMeshDataAtSeqFrame(time);
    }

    // Scene formats (glTF/FBX) always go through the per-frame builder, which
    // caches its builds - frozen files evaluate at the frozen frame, animated
    // ones at the requested time.
    if (_imp && _imp->sceneLoaded) {
        MeshDataPtr built = buildSceneMesh(time);
        if (!built) return built;
        // G1 copy-on-read (2026-10-17): hand out an immutable snapshot instead
        // of the cached build. Consumers (CyclesRender's worker-thread sync,
        // the GL viewport, downstream MeshProvider readers) previously shared
        // the cached object while a concurrent getMeshData at another time
        // mutated it in place - heap tearing, wrong-render across concurrent
        // consumers, and access violations deep in the readers (observed as
        // the recurring template-load crash inside syncSceneWithCamera).
        // Cost: one MeshData copy per call, taken under _meshMutex so the
        // snapshot is always consistent.
        return MeshDataPtr(new MeshData(*built));
    }

    // Frozen evaluation for .abc: substitute the frozen frame for the
    // timeline (the same freeze semantics the scene formats get).
    double effTime = time;
    if (_imp && _imp->freezeAtFrame.lock() && _imp->freezeAtFrame.lock()->getValue()) {
        effTime = (double)(_imp->freezeFrame.lock()
                               ? _imp->freezeFrame.lock()->getValue() : 1);
    }

    // Varying-topology .abc: serve the nearest sample's full MeshData (a
    // fresh copy — the payload cache material is immutable). Vertex lerp is
    // impossible across a topology boundary; the xform anim still interpolates.
    if (_imp && _imp->abcVaryingTopology && !_imp->abcVaryingSamples.empty()) {
        const int N = (int)_imp->abcVaryingSamples.size();
        KnobIntPtr foVar = _imp->frameOffset.lock();
        int idx = (int)std::floor(effTime - 1.0 - (double)(foVar ? foVar->getValue() : 0));
        if (idx < 0) idx = 0;
        if (idx >= N) idx = N - 1;
        MeshDataPtr pick = _imp->abcVaryingSamples[idx];
        if (pick) {
            MeshDataPtr out(new MeshData(*pick));
            if (out && _imp->hasAnimatedXform && _imp->numXformSamples > 0 &&
                !_imp->xformMatrices.empty()) {
                updateTransformAtTime(out.get(), effTime);
            }
            return out;
        }
    }

    if (_lastMeshData && effTime >= 0 && _imp) {
        if (_imp->hasAnimatedXform && _imp->numXformSamples > 0 &&
            !_imp->xformMatrices.empty()) {
            updateTransformAtTime(_lastMeshData.get(), effTime);
        }
        if (_imp->hasAnimatedVerts && _imp->numVertexSamples > 0 &&
            !_imp->vertexSamples.empty()) {
            updateVerticesAtTime(_lastMeshData.get(), effTime);
        }
        if (std::getenv("NATRON_DEBUG_GEOIO")) {
            std::fprintf(stderr,
                "[RG-ABC1] getMeshData t=%.2f animX=%d numXf=%u animV=%d numVs=%u v0=(%.4f,%.4f,%.4f)\n",
                effTime, (int)_imp->hasAnimatedXform,
                (unsigned)_imp->numXformSamples, (int)_imp->hasAnimatedVerts,
                (unsigned)_imp->numVertexSamples,
                _lastMeshData->vertices.size() >= 3 ? _lastMeshData->vertices[0] : 0.f,
                _lastMeshData->vertices.size() >= 3 ? _lastMeshData->vertices[1] : 0.f,
                _lastMeshData->vertices.size() >= 3 ? _lastMeshData->vertices[2] : 0.f);
        }
    }

    // G1 copy-on-read: the same immutable-snapshot contract as the scene
    // path above. The in-place updates stay (they own the mutation under
    // _meshMutex); consumers receive a copy of the result, never the shared
    // object itself.
    if (!_lastMeshData) return _lastMeshData;
    return MeshDataPtr(new MeshData(*_lastMeshData));
}

void
ReadGeo::updateTransformAtTime(MeshData* mesh, double time) const
{
    if (!mesh || !_imp->hasAnimatedXform || _imp->numXformSamples == 0) {
        return;
    }

    // Continuous sample index (frame 1 = sample 0). Bracket with floor/ceil
    // and linearly interpolate matrix components — without this, motion blur
    // sub-frame sampling returns snapped data and animated xforms don't blur.
    // Linear matrix interp isn't strictly correct for large rotations (would
    // need slerp on the rotation block) but at sub-frame deltas the error is
    // negligible.
    const int N = static_cast<int>(_imp->numXformSamples);
    KnobIntPtr foXf = _imp->frameOffset.lock();
    double tCont = time - 1.0 - (double)(foXf ? foXf->getValue() : 0);
    if (tCont < 0.0) tCont = 0.0;
    if (tCont > (double)(N - 1)) tCont = (double)(N - 1);

    const int idx0 = static_cast<int>(std::floor(tCont));
    const int idx1 = std::min(idx0 + 1, N - 1);
    const double alpha = tCont - (double)idx0;

    const float* m0 = &_imp->xformMatrices[idx0 * 16];
    const float* m1 = &_imp->xformMatrices[idx1 * 16];
    if (idx0 == idx1 || alpha < 1e-9) {
        std::memcpy(mesh->transform, m0, 16 * sizeof(float));
    } else {
        const float a = static_cast<float>(alpha);
        const float oneMinusA = 1.0f - a;
        for (int i = 0; i < 16; ++i) {
            mesh->transform[i] = m0[i] * oneMinusA + m1[i] * a;
        }
    }
}

void
ReadGeo::updateVerticesAtTime(MeshData* mesh, double time) const
{
    if (!mesh || !_imp->hasAnimatedVerts || _imp->numVertexSamples == 0) {
        return;
    }

    // Continuous sample index (frame 1 = sample 0), then lerp between the
    // two bracket samples. Without sub-frame interpolation, motion blur
    // sampling at non-integer times returns snapped vertices and animated
    // meshes don't blur.
    // For 24fps source + project we still get 1:1 at integer frames; for
    // mismatched rates the playback will be off until we add proper
    // sourceFps + projectFps + Frame Offset mapping (mirrors ReadAlembicArchive's
    // timeMode 1 path).
    const int N = static_cast<int>(_imp->numVertexSamples);
    KnobIntPtr foXf = _imp->frameOffset.lock();
    double tCont = time - 1.0 - (double)(foXf ? foXf->getValue() : 0);
    if (tCont < 0.0) tCont = 0.0;
    if (tCont > (double)(N - 1)) tCont = (double)(N - 1);

    const int idx0 = static_cast<int>(std::floor(tCont));
    const int idx1 = std::min(idx0 + 1, N - 1);
    const double alpha = tCont - (double)idx0;

    const std::vector<float>& s0 = _imp->vertexSamples[idx0];
    if (s0.empty() || s0.size() != mesh->vertices.size()) {
        // Sample missing or mismatched topology — skip (mesh keeps its current
        // verts, no flicker).
        return;
    }
    bumpMeshVersion(*mesh);   // vertices rewritten in place below: GPU caches must re-upload

    if (idx0 == idx1 || alpha < 1e-9) {
        std::memcpy(mesh->vertices.data(), s0.data(), s0.size() * sizeof(float));
        return;
    }

    const std::vector<float>& s1 = _imp->vertexSamples[idx1];
    if (s1.size() != s0.size()) {
        // Topology mismatch between brackets — fall back to lower sample.
        std::memcpy(mesh->vertices.data(), s0.data(), s0.size() * sizeof(float));
        return;
    }

    const float a = static_cast<float>(alpha);
    const float oneMinusA = 1.0f - a;
    float* dst = mesh->vertices.data();
    const float* src0 = s0.data();
    const float* src1 = s1.data();
    const size_t n = s0.size();
    for (size_t k = 0; k < n; ++k) {
        dst[k] = src0[k] * oneMinusA + src1[k] * a;
    }
}

// ---------------------------------------------------------------------------
// Render (outputs a 1x1 transparent image, same as Light3D / Scene3D)
// ---------------------------------------------------------------------------

StatusEnum
ReadGeo::getRegionOfDefinition(U64 /*hash*/, double /*time*/, const RenderScale& /*scale*/,
                               ViewIdx /*view*/, RectD* rod)
{
    rod->x1 = 0;
    rod->y1 = 0;
    rod->x2 = 1;
    rod->y2 = 1;
    return eStatusOK;
}

StatusEnum
ReadGeo::getPreferredMetadata(NodeMetadata& metadata)
{
    // Declare this node as frame-varying when the loaded file carries
    // animated content: scene formats via the archive runtime's animation
    // flags (node channels / skins / FBX animation stack), .abc via the
    // transform/vertex sample counts. Required so downstream Scene3D +
    // ScanlineRender hashes change per frame, otherwise the image cache
    // freezes the render output on a single frame even though the geometry
    // actually animates. The 3D viewport bypasses this cache so it always
    // shows live motion; CyclesRender sets frame-varying on its own node
    // which is why Cycles worked while ScanlineRender did not.
    //
    // A frozen file is static by definition — never frame-varying, so the
    // cache does its job (one render reused across all frames).
    if (!_imp) {
        return eStatusOK;
    }
    // Object-hierarchy mode: freeze knobs are not visible there — the mode is
    // frame-varying whenever the archive has animation or a sequence is
    // loaded (the ReadGeoArchive metadata rule).
    if (isMultiEmit()) {
        if (_imp->seq.isSequence || (_imp->sceneLoaded && _imp->rt.hasAnimation)) {
            metadata.setIsFrameVarying(true);
            return eStatusOK;
        }
        // Alembic multi-emit: animated content = multi-sample xform OR
        // animated verts (the ReadAlembicArchive metadata rule).
        if (_imp->abcLoaded) {
            for (std::size_t i = 0; i < _imp->abcEntries.size(); ++i) {
                const RgAbcEntry& e = _imp->abcEntries[i];
                if (e.isMesh ? e.hasAnimatedVerts : (e.sampleMatrices.size() > 1)) {
                    metadata.setIsFrameVarying(true);
                    return eStatusOK;
                }
            }
        }
        // Animated user morph weights still make the node time-varying.
        KnobBoolPtr uf = _imp->useFileMorphWeights.lock();
        if (uf && !uf->getValue()) {
            for (std::size_t i = 0; i < _imp->morphWeightKnobs.size(); ++i) {
                KnobDoublePtr k = _imp->morphWeightKnobs[i].lock();
                if (k && k->isAnimated(0, ViewSpec(0))) {
                    metadata.setIsFrameVarying(true);
                    break;
                }
            }
        }
        return eStatusOK;
    }
    const bool frozen = _imp->freezeAtFrame.lock() &&
                        _imp->freezeAtFrame.lock()->getValue();
    if (frozen) {
        return eStatusOK;
    }
    // A loaded file sequence is frame-varying by construction (the frame
    // files are independent), regardless of the file format or its own
    // animation flags.
    if (_imp->seq.isSequence) {
        metadata.setIsFrameVarying(true);
        return eStatusOK;
    }
    if (_imp->sceneLoaded) {
        if (_imp->rt.hasAnimation) {
            metadata.setIsFrameVarying(true);
        }
        // Animated user morph weights (Use File Morph Weights off) also make
        // the node time-varying — the file-animation checks above don't see
        // knob animation.
        KnobBoolPtr uf = _imp->useFileMorphWeights.lock();
        if (uf && !uf->getValue()) {
            for (std::size_t i = 0; i < _imp->morphWeightKnobs.size(); ++i) {
                KnobDoublePtr k = _imp->morphWeightKnobs[i].lock();
                if (k && k->isAnimated(0, ViewSpec(0))) {
                    metadata.setIsFrameVarying(true);
                    break;
                }
            }
        }
        return eStatusOK;
    }
    if (_imp->hasAnimatedXform || _imp->hasAnimatedVerts) {
        metadata.setIsFrameVarying(true);
    }
    return eStatusOK;
}

StatusEnum
ReadGeo::render(const RenderActionArgs& /*args*/)
{
    return eStatusOK;
}

// ---------------------------------------------------------------------------
// MaterialProvider
// ---------------------------------------------------------------------------

void
ReadGeo::getMaterialBaseColor(double time, double& r, double& g, double& b) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) {
            mat->getMaterialBaseColor(time, r, g, b);
            return;
        }
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            r = _imp->rt.data.materials[0].baseColor[0];
            g = _imp->rt.data.materials[0].baseColor[1];
            b = _imp->rt.data.materials[0].baseColor[2];
            return;
        }
        // No file materials: fall through to the knobs (the single-mesh
        // fallback) — the hardcoded 0.7 grey rendered no-material archives
        // ~10% darker than single-mesh mode (liquid.abc brightness gap).
    }
    KnobColorPtr c = _imp->baseColor.lock();
    if (c) { r = c->getValueAtTime(time, 0); g = c->getValueAtTime(time, 1); b = c->getValueAtTime(time, 2); }
    else { r = 0.8; g = 0.8; b = 0.8; }
}

double ReadGeo::getMaterialRoughness(double time) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) return mat->getMaterialRoughness(time);
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].roughness;
        }
        // No file materials: fall through to the knob (single-mesh fallback).
    }
    KnobDoublePtr k = _imp->roughness.lock(); return k ? k->getValueAtTime(time) : 0.5;
}

double ReadGeo::getMaterialMetallic(double time) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) return mat->getMaterialMetallic(time);
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].metallic;
        }
        // No file materials: fall through to the knob (single-mesh fallback).
    }
    KnobDoublePtr k = _imp->metallic.lock(); return k ? k->getValueAtTime(time) : 0.0;
}

double ReadGeo::getMaterialSpecular(double time) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) return mat->getMaterialSpecular(time);
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].specular;
        }
        // No file materials: fall through to the knob (single-mesh fallback).
    }
    KnobDoublePtr k = _imp->specular.lock(); return k ? k->getValueAtTime(time) : 0.5;
}

void
ReadGeo::getMaterialEmission(double time, double& r, double& g, double& b, double& strength) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) {
            mat->getMaterialEmission(time, r, g, b, strength);
            return;
        }
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            r = _imp->rt.data.materials[0].emission[0];
            g = _imp->rt.data.materials[0].emission[1];
            b = _imp->rt.data.materials[0].emission[2];
            strength = _imp->rt.data.materials[0].emissionStrength;
            return;
        }
        // No file materials: fall through to the knobs (single-mesh fallback).
    }
    KnobColorPtr c = _imp->emissionColor.lock();
    if (c) { r = c->getValueAtTime(time, 0); g = c->getValueAtTime(time, 1); b = c->getValueAtTime(time, 2); }
    else { r = 1.0; g = 1.0; b = 1.0; }
    KnobDoublePtr s = _imp->emissionStrength.lock();
    strength = s ? s->getValueAtTime(time) : 0.0;
}

double ReadGeo::getMaterialTransmission(double time) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) return mat->getMaterialTransmission(time);
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].transmission;
        }
        // No file materials: fall through to the knob (single-mesh fallback).
    }
    KnobDoublePtr k = _imp->transmission.lock(); return k ? k->getValueAtTime(time) : 0.0;
}

double ReadGeo::getMaterialIOR(double time) const
{
    if (isMultiEmit()) {
        if (MaterialProvider* mat = getConnectedMaterial()) return mat->getMaterialIOR(time);
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].ior;
        }
        // No file materials: fall through to the knob (single-mesh fallback).
    }
    KnobDoublePtr k = _imp->ior.lock(); return k ? k->getValueAtTime(time) : 1.45;
}

std::string ReadGeo::getMaterialDiffuseColorspace() const
{
    if (isMultiEmit()) {
        // Multi-emit: the entry adapters pin file textures to sRGB (the
        // ReadGeoArchive contract); node-level diffuse coloring is unused.
        if (MaterialProvider* mat = getConnectedMaterial()) {
            return mat->getMaterialDiffuseColorspace();
        }
        return "sRGB";
    }
    KnobChoicePtr k = _imp->diffuseColorspace.lock();
    int idx = k ? k->getValue() : 0;
    const char* names[] = {"sRGB", "Linear", "ACEScg", "Raw"};
    return (idx >= 0 && idx < 4) ? names[idx] : "sRGB";
}

std::string ReadGeo::getMaterialTextureFile() const
{
    if (isMultiEmit()) {
        // The first material-bearing part's diffuse map — single-mesh
        // texture-albedo semantics on the archive-mode node level.
        if (MaterialProvider* mat = getConnectedMaterial()) {
            return mat->getMaterialTextureFile();
        }
        if (_imp && !_imp->rt.data.materials.empty() && _imp->rt.data.materials[0].present) {
            return _imp->rt.data.materials[0].diffuseMapPath;
        }
        return std::string();
    }
    KnobFilePtr k = _imp->textureFile.lock(); return k ? k->getValue() : std::string();
}

const GeoImportMaterial*
ReadGeo::activeFileMaterial() const
{
    if (!_imp) return nullptr;
    const GeoArchiveResult& data = _imp->rt.data;
    if (data.materials.empty() || _imp->meshEntries.empty()) return nullptr;
    int chosenIdx = 0;
    if (KnobChoicePtr objKnob = _imp->objectPath.lock()) {
        chosenIdx = objKnob->getValue();
    }
    if (chosenIdx < 0) chosenIdx = 0;
    if (chosenIdx > 0) {
        if ((std::size_t)chosenIdx > _imp->meshEntries.size()) return nullptr;
        const int nodeIdx = _imp->meshEntries[chosenIdx - 1];
        if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) return nullptr;
        const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
        if (nd.meshIndex < 0 || nd.meshIndex >= (int)data.meshes.size()) return nullptr;
        const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
        if (md.materialIndex < 0 || md.materialIndex >= (int)data.materials.size()) {
            return nullptr;
        }
        const GeoImportMaterial& m = data.materials[md.materialIndex];
        return m.present ? &m : nullptr;
    }
    for (std::size_t i = 0; i < _imp->meshEntries.size(); ++i) {
        const int nodeIdx = _imp->meshEntries[i];
        if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) continue;
        const GeoArchiveNodeData& nd = data.nodes[nodeIdx];
        if (nd.meshIndex < 0 || nd.meshIndex >= (int)data.meshes.size()) continue;
        const GeoArchiveMeshData& md = data.meshes[nd.meshIndex];
        if (md.materialIndex < 0 || md.materialIndex >= (int)data.materials.size()) continue;
        if (data.materials[md.materialIndex].present) {
            return &data.materials[md.materialIndex];
        }
    }
    return nullptr;
}

// PBR map slots have no ReadGeo knobs (only the diffuse map is mirrored into
// textureFile) — serve them straight from the active file material. Without
// this the merged single-mesh Cycles shader rendered from scalar rough/metal
// factors while multi-emit entries wired the file's metallicRoughness/normal
// maps, so the same file shaded darker with crushed highlights in single-mesh
// mode (bugset #2: cobra-concept.glb).
std::string ReadGeo::getMaterialNormalMapFile() const
{
    const GeoImportMaterial* m = activeFileMaterial();
    return m ? m->normalMapPath : std::string();
}

std::string ReadGeo::getMaterialRoughnessMapFile() const
{
    const GeoImportMaterial* m = activeFileMaterial();
    return m ? m->metallicRoughnessMapPath : std::string();
}

std::string ReadGeo::getMaterialMetallicMapFile() const
{
    const GeoImportMaterial* m = activeFileMaterial();
    // ORM packs where blue is AO must not read that channel as metallic
    // (same rule as the multi-emit entry adapter).
    return (m && m->ormMetallicEnabled) ? m->metallicRoughnessMapPath : std::string();
}

std::string ReadGeo::getMaterialOpacityMapFile() const
{
    const GeoImportMaterial* m = activeFileMaterial();
    return m ? m->opacityMapPath : std::string();
}

bool ReadGeo::hasMaterialInput() const
{
    EffectInstancePtr inp = skipDots(getInput(0));
    return inp && dynamic_cast<MaterialProvider*>(inp.get()) != nullptr;
}

MaterialProvider* ReadGeo::getConnectedMaterial() const
{
    EffectInstancePtr inp = skipDots(getInput(0));
    return inp ? dynamic_cast<MaterialProvider*>(inp.get()) : nullptr;
}

bool
ReadGeo::getSubdivisionParams(double time, SubdivisionParams* out) const
{
    return readSubdivisionKnobs(_imp->subdKnobs, time, out);
}

NATRON_NAMESPACE_EXIT
NATRON_NAMESPACE_USING

#include "moc_ReadGeo.cpp"
