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

#include "ReadGeoImport.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <vector>

NATRON_NAMESPACE_ENTER

// --- shared math helpers for the archive importers/evaluators ---------------

void
geoArchiveMatIdentity(float m[16])
{
    for (int i = 0; i < 16; ++i) m[i] = (i % 5 == 0) ? 1.0f : 0.0f;
}

// Sanitize a file name into a safe path prefix (runs of alphanumerics, dash,
// dot, underscore; everything else becomes '_') so a source file's texture
// label can stage into its side folder.
std::string
importSanitizeFilePrefix(const std::string& name)
{
    std::string out;
    out.reserve(name.size());
    for (std::size_t i = 0; i < name.size() && out.size() < 64; ++i) {
        const unsigned char ch = (unsigned char)name[i];
        if (std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.') {
            out.push_back((char)ch);
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    if (out.empty()) {
        out = "texture";
    }
    return out;
}

// out = a * b (column-major; out must not alias a or b)
void
geoArchiveMatMul(const float a[16], const float b[16], float out[16])
{
    float r[16];
    for (int c = 0; c < 4; ++c) {
        for (int rw = 0; rw < 4; ++rw) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) {
                s += a[k * 4 + rw] * b[c * 4 + k];
            }
            r[c * 4 + rw] = s;
        }
    }
    std::memcpy(out, r, sizeof(r));
}

// Column-major TRS composition from translation + (x,y,z,w) quaternion +
// per-axis scale — the glTF node transform and the rest pose of FBX nodes.
void
geoArchiveComposeTRS(const float t[3], const float q[4], const float s[3], float out[16])
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];

    const float xy = 2.0f * x * y, xz = 2.0f * x * z, yz = 2.0f * y * z;
    const float wx = 2.0f * w * x, wy = 2.0f * w * y, wz = 2.0f * w * z;
    const float xx = 2.0f * x * x, yy = 2.0f * y * y, zz = 2.0f * z * z;

    out[0]  = (1.0f - yy - zz) * s[0]; out[1]  = (xy + wz) * s[0];
    out[2]  = (xz - wy) * s[0];        out[3]  = 0.0f;
    out[4]  = (xy - wz) * s[1];        out[5]  = (1.0f - xx - zz) * s[1];
    out[6]  = (yz + wx) * s[1];        out[7]  = 0.0f;
    out[8]  = (xz + wy) * s[2];        out[9]  = (yz - wx) * s[2];
    out[10] = (1.0f - xx - yy) * s[2]; out[11] = 0.0f;
    out[12] = t[0]; out[13] = t[1]; out[14] = t[2]; out[15] = 1.0f;
}

void
importBakeXform(std::vector<float>& verts, const float m[16])
{
    // Column-major: x' = m[0]*x + m[4]*y + m[8]*z + m[12], etc. W is assumed 1
    // (no projective transforms come out of glTF nodes / ufbx matrices).
    for (std::size_t i = 0; i + 2 < verts.size(); i += 3) {
        const float x = verts[i];
        const float y = verts[i + 1];
        const float z = verts[i + 2];
        verts[i]     = m[0] * x + m[4] * y + m[8] * z + m[12];
        verts[i + 1] = m[1] * x + m[5] * y + m[9] * z + m[13];
        verts[i + 2] = m[2] * x + m[6] * y + m[10] * z + m[14];
    }
}

void
applyGeoMorphSet(MeshData& mesh, const GeoMorphSet& morphs, const float* weights)
{
    if (!weights || morphs.targets.empty()) return;
    const std::size_t numVerts = mesh.numVertices;
    float* verts = mesh.vertices.empty() ? NULL : mesh.vertices.data();
    if (!verts) return;

    for (std::size_t t = 0; t < morphs.targets.size(); ++t) {
        const float w = weights[t];
        if (w == 0.0f) continue;
        const GeoMorphTarget& tgt = morphs.targets[t];
        if (tgt.indices.empty()) {
            // Dense target (glTF): deltas for every vertex.
            const std::size_t n = std::min(numVerts, tgt.deltas.size() / 3);
            for (std::size_t v = 0; v < n; ++v) {
                verts[v * 3]     += w * tgt.deltas[v * 3];
                verts[v * 3 + 1] += w * tgt.deltas[v * 3 + 1];
                verts[v * 3 + 2] += w * tgt.deltas[v * 3 + 2];
            }
        } else {
            // Sparse target (FBX blend shape): parallel index/delta arrays.
            const std::size_t n = tgt.indices.size();
            for (std::size_t i = 0; i < n; ++i) {
                const unsigned int vi = tgt.indices[i];
                if ((std::size_t)vi >= numVerts) continue;
                verts[(std::size_t)vi * 3]     += w * tgt.deltas[i * 3];
                verts[(std::size_t)vi * 3 + 1] += w * tgt.deltas[i * 3 + 1];
                verts[(std::size_t)vi * 3 + 2] += w * tgt.deltas[i * 3 + 2];
            }
        }
    }
}

std::string
geoArchiveEncodeMorphList(const std::vector<GeoMorphTargetRef>& targets)
{
    std::string out;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const GeoMorphTargetRef& t = targets[i];
        std::string label = t.label;
        for (std::size_t c = 0; c < label.size(); ++c) {
            const char ch = label[c];
            if (ch == '|' || ch == '\n' || ch == '\r' || ch == '\t') label[c] = ' ';
        }
        if (!out.empty()) out += '\n';
        out += std::to_string(t.setId);
        out += '|';
        out += std::to_string(t.targetIdx);
        out += '|';
        out += label;
    }
    return out;
}

bool
geoArchiveDecodeMorphList(const std::string& s, std::vector<GeoMorphTargetRef>* out)
{
    if (!out) return false;
    out->clear();
    std::size_t pos = 0;
    while (pos <= s.size()) {
        std::size_t nl = s.find('\n', pos);
        if (nl == std::string::npos) nl = s.size();
        std::string line = s.substr(pos, nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) {
            const std::size_t p1 = line.find('|');
            const std::size_t p2 = (p1 == std::string::npos) ? std::string::npos
                                                             : line.find('|', p1 + 1);
            if (p1 == std::string::npos || p2 == std::string::npos) {
                out->clear();
                return false;
            }
            GeoMorphTargetRef t;
            t.setId = std::atoi(line.substr(0, p1).c_str());
            t.targetIdx = std::atoi(line.substr(p1 + 1, p2 - p1 - 1).c_str());
            t.label = line.substr(p2 + 1);
            out->push_back(t);
        }
        if (nl == s.size()) break;
        pos = nl + 1;
    }
    return true;
}

void
importBuildEdgeIndices(MeshData* mesh)
{
    mesh->edgeIndices.clear();
    mesh->edgeIndices.reserve(mesh->faceIndices.size() * 2);
    const std::size_t nv = mesh->numVertices;
    std::size_t off = 0;
    for (std::size_t f = 0; f < mesh->faceCounts.size(); ++f) {
        const int c = mesh->faceCounts[f];
        if (c < 2 || off + (std::size_t)c > mesh->faceIndices.size()) {
            off += (std::size_t)std::max(0, c);
            continue;
        }
        for (int i = 0; i < c; ++i) {
            const int a = mesh->faceIndices[off + i];
            const int b = mesh->faceIndices[off + ((i + 1) % c)];
            if (a >= 0 && (std::size_t)a < nv && b >= 0 && (std::size_t)b < nv) {
                mesh->edgeIndices.push_back(a);
                mesh->edgeIndices.push_back(b);
            }
        }
        off += (std::size_t)c;
    }
}

std::string
importWriteEmbeddedTexture(const void* bytes, std::size_t size, const char* tag,
                           const std::string& outDir, const std::string& outName)
{
    if (!bytes || size < 8) return std::string();

    // Sniff the image type from the magic bytes (covers GLB buffer views and
    // FBX embedded content, which may or may not carry a mime type).
    const unsigned char* b = (const unsigned char*)bytes;
    const char* ext;
    if (b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') {
        ext = "png";
    } else if (b[0] == 0xFF && b[1] == 0xD8) {
        ext = "jpg";
    } else {
        return std::string(); // WebP/Basisu etc. need a transcoder — not staged yet
    }

    // FNV-1a 64-bit over the content: identical textures map to one temp file.
    unsigned long long h = 1469598103934665603ULL;
    const unsigned char* p = (const unsigned char*)bytes;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= (unsigned long long)p[i];
        h *= 1099511628211ULL;
    }

    // Side folder staging (DCC-style "<file>.fbm" next to the source):
    // <outDir>/<sanitized outName>_<fnv1a-hash>.<ext>. The folder is created
    // on demand; any failure (read-only location, invalid path...) or an
    // empty outDir falls back to the TEMP path below.
    std::string   outPath;
    const char*   tmpDir = std::getenv("TEMP") ? std::getenv("TEMP") : "/tmp";
    if (!outDir.empty()) {
        std::string dir = outDir;
        while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) {
            dir.pop_back();
        }
        if (!dir.empty()) {
            std::error_code   ec;
            std::filesystem::create_directories(dir, ec);
            if (!ec && std::filesystem::is_directory(dir, ec)) {
                std::string base = importSanitizeFilePrefix(outName.empty() ? tag : outName);
                std::ostringstream os;
                os << dir << '/' << base << '_' << std::hex << std::setw(16)
                   << std::setfill('0') << h << '.' << ext;
                outPath = os.str();
            }
        }
    }
    if (outPath.empty()) {
        std::ostringstream os;
        os << tmpDir << "/natron_" << tag << '_' << std::hex << std::setw(16)
           << std::setfill('0') << h << '.' << ext;
        outPath = os.str();
    }

    // Reuse an existing file with the same content hash (no rewrite).
    FILE* probe = fopen(outPath.c_str(), "rb");
    if (probe) {
        fclose(probe);
        return outPath;
    }

    FILE* f = fopen(outPath.c_str(), "wb");
    if (!f) return std::string();
    const std::size_t written = fwrite(bytes, 1, size, f);
    fclose(f);
    if (written != size) {
        remove(outPath.c_str());
        return std::string();
    }
    return outPath;
}

// --- GeoArchiveRuntime ------------------------------------------------------

// Shared per-frame runtime for the archive-backed nodes (ReadGeo,
// ReadGeoArchive). The archive data itself is guarded by the OWNING NODE's
// data mutex (ReadGeoArchive's archiveMutex / ReadGeo's _meshMutex); only the
// frame cache is guarded here.

GeoArchiveRuntime::GeoArchiveRuntime() = default;

GeoArchiveRuntime::~GeoArchiveRuntime()
{
    if (fbxScene) freeFbxArchiveScene(fbxScene);
    if (usdStage) freeUsdStage(usdStage);
}

void
GeoArchiveRuntime::clear()
{
    if (fbxScene) {
        freeFbxArchiveScene(fbxScene);
        fbxScene = NULL;
    }
    if (usdStage) {
        freeUsdStage(usdStage);
        usdStage = NULL;
    }
    isFbx = false;
    isUsd = false;
    hasAnimation = false;
    animTimeBegin = 0.0;
    animTimeEnd = 0.0;
    data = GeoArchiveResult();
    // A cleared runtime has no morph sets — stale override entries must not
    // leak into the next parse (set ids restart at 0).
    morphOverrideEnabled = false;
    morphOverrideWeights.clear();
    // The bake post-pass flag is per-load semantics (multi-emit sets it from
    // the Bake Transforms knob; the single-mesh paths apply transforms in
    // their own build step and need file-space payloads). It must not leak
    // across a mode flip: single→multi→single otherwise baked the root
    // transform into the eval AND applied worldMatrixAt again in the merge
    // — the double rotation/scale behind the toggle-drift bug.
    bakeMeshWorld = false;
    {
        std::lock_guard<std::mutex> fl(frameMutex);
        frameCache.clear();
    }
}

void
GeoArchiveRuntime::clearFrameCache()
{
    std::lock_guard<std::mutex> fl(frameMutex);
    frameCache.clear();
}

namespace {

// Compose the entry's world matrix from an ALREADY-EVALUATED frame's node
// locals (chain walk using data.nodes' parent indices), with the file's root
// normalization composed once at the top — the same arithmetic worldMatrixAt
// does — used by the bake post-pass below, which must not re-enter
// ensureFrameState.
void
arcWorldFromLocals(const GeoArchiveResult& data,
                   const std::vector<float>& nodeLocals,
                   int nodeIdx, float outWorld[16])
{
    geoArchiveMatIdentity(outWorld);
    if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) return;

    std::vector<int> chain;
    int cur = nodeIdx;
    while (cur >= 0) {
        chain.push_back(cur);
        cur = (cur < (int)data.nodes.size()) ? data.nodes[cur].parentIndex : -1;
    }
    for (int ci = (int)chain.size() - 1; ci >= 0; --ci) {
        const float* local = &nodeLocals[(std::size_t)chain[ci] * 16];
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
    if (data.rootMatrix.size() == 16) {
        float r[16];
        geoArchiveMatMul(data.rootMatrix.data(), outWorld, r);
        std::memcpy(outWorld, r, sizeof(r));
    }
}

} // anonymous namespace

std::shared_ptr<const GeoArchiveFrameEval>
GeoArchiveRuntime::ensureFrameState(double fps, int key) const
{
    {
        std::lock_guard<std::mutex> fl(frameMutex);
        std::map<int, std::shared_ptr<const GeoArchiveFrameEval>>::const_iterator it =
            frameCache.find(key);
        if (it != frameCache.end()) return it->second;
    }

    // Serialize the evaluation itself: tinyusdz Stage lookups and
    // ufbx_evaluate_scene are not thread-safe, yet the GUI (viewport) and the
    // render thread can both call here for the same runtime. Re-check the cache
    // after taking the lock so a racing thread's result is reused.
    std::lock_guard<std::mutex> evalLock(evalMutex);
    {
        std::lock_guard<std::mutex> fl(frameMutex);
        std::map<int, std::shared_ptr<const GeoArchiveFrameEval>>::const_iterator it =
            frameCache.find(key);
        if (it != frameCache.end()) return it->second;
    }

    GeoArchiveFrameEval* st = new GeoArchiveFrameEval();
    std::shared_ptr<const GeoArchiveFrameEval> state(st);

    const double srcTime = (double)key / (fps > 0.0 ? fps : 24.0);

    // User morph-weight override snapshot (caller holds the data guard, so
    // reading the flags/map here is race-free).
    GeoArchiveMorphOverride ovr;
    ovr.enabled = morphOverrideEnabled;
    ovr.weights = &morphOverrideWeights;

    if (isFbx) {
        std::string err;
        if (!evaluateFbxArchiveFrame(fbxScene, data, srcTime, *st, err, &ovr)) {
            // Evaluation failure: identity locals + rest meshes — never a
            // half-evaluated scene.
            st->nodeLocals.assign(data.nodes.size() * 16, 0.0f);
            for (std::size_t i = 0; i < data.nodes.size(); ++i) {
                geoArchiveMatIdentity(&st->nodeLocals[i * 16]);
            }
            st->deformed.resize(data.meshes.size());
            for (std::size_t m = 0; m < data.meshes.size(); ++m) {
                st->deformed[m] = data.meshes[m].mesh;
            }
        }
    } else if (isUsd) {
        std::string err;
        const bool ok = usdStage
            ? evaluateUsdArchiveFrame(usdStage, data, srcTime, *st, err, &ovr)
            : evaluateUsdNeutralArchiveFrame(data, srcTime, *st, err, &ovr);
        if (!ok) {
            // Evaluation failure: identity locals + rest meshes — never a
            // half-evaluated scene.
            st->nodeLocals.assign(data.nodes.size() * 16, 0.0f);
            for (std::size_t i = 0; i < data.nodes.size(); ++i) {
                geoArchiveMatIdentity(&st->nodeLocals[i * 16]);
            }
            st->deformed.resize(data.meshes.size());
            for (std::size_t m = 0; m < data.meshes.size(); ++m) {
                st->deformed[m] = data.meshes[m].mesh;
            }
        }
    } else {
        evaluateGltfArchiveFrame(data, srcTime, *st, &ovr);
    }

    // NOTE: the file's root normalization (FBX unit/axes compensation) is NOT
    // folded into the locals here — it must compose ONCE at the top of every
    // chain, and folding it into root-level LOCALS in place would scale the
    // file-space translations of their descendants twice (the deep locals are
    // still in file units). The owning node exposes it through
    // ArchiveProvider::getRootMatrix so every chain — SceneGraph emission,
    // worldMatrixAt, the bake post-pass — composes rootMatrix * chain the
    // same way. ensureFrameState therefore serves raw FILE-SPACE locals +
    // payloads; the bake post-pass below is the only consumer-side fold.

    // Bake post-pass: when enabled, transform every mesh payload through its
    // entry's world matrix (composed from THIS frame's node locals) so the
    // mesh data is already in world space. Identity worlds keep the input
    // payload (skinned glTF payloads are already world-space; rigid parts at
    // the origin don't need a copy).
    if (bakeMeshWorld && !data.nodes.empty()) {
        std::vector<int> meshOwner(data.meshes.size(), -1);
        for (std::size_t i = 0; i < data.nodes.size(); ++i) {
            const GeoArchiveNodeData& nd = data.nodes[i];
            if (nd.isMesh && nd.meshIndex >= 0 &&
                nd.meshIndex < (int)meshOwner.size() && meshOwner[nd.meshIndex] < 0) {
                meshOwner[nd.meshIndex] = (int)i;
            }
        }
        for (std::size_t m = 0; m < data.meshes.size(); ++m) {
            if (!st->deformed[m] || meshOwner[m] < 0) continue;
            float world[16];
            arcWorldFromLocals(data, st->nodeLocals, meshOwner[m], world);
            bool identity = true;
            for (int i = 0; i < 16; ++i) {
                if ((i % 5 == 0) ? (world[i] != 1.0f) : (world[i] != 0.0f)) { identity = false; break; }
            }
            if (identity) continue;
            MeshDataPtr baked(new MeshData(*st->deformed[m]));
            importBakeXform(baked->vertices, world);
            st->deformed[m] = baked;
        }
    }

    std::lock_guard<std::mutex> fl(frameMutex);
    std::pair<std::map<int, std::shared_ptr<const GeoArchiveFrameEval>>::iterator, bool> ins =
        frameCache.insert(std::make_pair(key, state));
    return ins.first->second;
}

void
GeoArchiveRuntime::nodeLocalAt(int nodeIdx, double time, double fps,
                               int frameOffset, float out[16]) const
{
    geoArchiveMatIdentity(out);
    if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) return;

    const double f = time - 1.0 - (double)frameOffset;
    const int k0 = (int)std::floor(f);
    const double frac = f - (double)k0;

    std::shared_ptr<const GeoArchiveFrameEval> st0 = ensureFrameState(fps, k0);
    std::shared_ptr<const GeoArchiveFrameEval> st1 = st0;
    if (frac > 1e-9) {
        st1 = ensureFrameState(fps, k0 + 1);
    }

    const float* a = &st0->nodeLocals[(std::size_t)nodeIdx * 16];
    const float* b = &st1->nodeLocals[(std::size_t)nodeIdx * 16];
    if (st0 == st1 || frac < 1e-9) {
        std::memcpy(out, a, 16 * sizeof(float));
    } else {
        const float al = (float)frac;
        const float oneMinusA = 1.0f - al;
        for (int i = 0; i < 16; ++i) {
            out[i] = a[i] * oneMinusA + b[i] * al;
        }
    }
}

void
GeoArchiveRuntime::worldMatrixAt(int nodeIdx, double time, double fps,
                                 int frameOffset, float outWorld[16]) const
{
    geoArchiveMatIdentity(outWorld);
    if (nodeIdx < 0 || nodeIdx >= (int)data.nodes.size()) return;

    // Walk the parent chain from the entry to the root, then compose
    // rootMatrix * (root -> ... -> entry) (column-major). The root matrix
    // (FBX unit/axes normalization) composes once at the chain top, so the
    // file-space translations deeper in the chain are converted at the end
    // — the same arithmetic SceneGraph does with the root matrix on the
    // archive-root SceneNode.
    std::vector<int> chain;
    int cur = nodeIdx;
    while (cur >= 0) {
        chain.push_back(cur);
        cur = (cur < (int)data.nodes.size()) ? data.nodes[cur].parentIndex : -1;
    }

    for (int ci = (int)chain.size() - 1; ci >= 0; --ci) {
        float local[16];
        nodeLocalAt(chain[ci], time, fps, frameOffset, local);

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

    if (data.rootMatrix.size() == 16) {
        float r[16];
        geoArchiveMatMul(data.rootMatrix.data(), outWorld, r);
        std::memcpy(outWorld, r, sizeof(r));
    }
}

bool
GeoArchiveRuntime::loadFile(const std::string& path, bool reverseWinding, std::string& err,
                            const std::function<bool(double)>* progress)
{
    const bool dbgT = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    const std::chrono::steady_clock::time_point tStart =
        std::chrono::steady_clock::now();
    auto stamp = [dbgT, tStart](const char* what) {
        if (!dbgT) return;
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tStart;
        std::fprintf(stderr, "[GEOIO] rt %-14s %.3fs\n", what, d.count());
    };
    clear();
    stamp("clear");

    // Format dispatch on the lowercase extension.
    std::string ext;
    {
        const std::size_t dot = path.find_last_of('.');
        if (dot != std::string::npos) {
            ext = path.substr(dot);
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return (char)std::tolower(c); });
        }
    }

    if (ext == ".glb" || ext == ".gltf") {
        data = loadGltfArchiveImport(path);
    } else if (ext == ".fbx") {
        isFbx = true;
        data = loadFbxArchiveImport(path, &fbxScene);
    } else if (ext == ".usd" || ext == ".usda" || ext == ".usdc" || ext == ".usdz") {
        isUsd = true;
        // OpenUSD (pxr) out-of-process helper when enabled; tinyusdz otherwise
        // and as the fallback when the helper is missing/fails.
        if (usdOpenUsdHelperEnabled()) {
            std::string helperErr;
            data = loadUsdArchiveViaOpenUsdHelper(path, helperErr, progress);
            if (!data.ok) {
                // A user cancellation is not a helper failure: never fall back
                // to the (also blocking) tinyusdz parse.
                if (helperErr == "cancelled") {
                    err = "cancelled";
                    return false;
                }
                if (std::getenv("NATRON_DEBUG_GEOIO") && !helperErr.empty()) {
                    std::fprintf(stderr, "[GEOIO] OpenUSD helper unavailable, "
                                         "falling back to tinyusdz: %s\n",
                                 helperErr.c_str());
                }
                data = loadUsdArchiveImport(path, &usdStage);
            }
        } else {
            data = loadUsdArchiveImport(path, &usdStage);
        }
    } else {
        err = "Unsupported file extension for the scene-format reader. "
              "Use .glb, .gltf, .fbx, .usd, .usda, .usdc or .usdz.";
        return false;
    }

    stamp("dispatch");
    if (!data.ok) {
        err = data.error.empty() ? std::string("The file could not be parsed.") : data.error;
        return false;
    }

    data.reverseWinding = reverseWinding;
    if (reverseWinding) {
        for (GeoArchiveMeshData& md : data.meshes) {
            if (md.mesh) reverseMeshWinding(*md.mesh);
        }
    }
    stamp("reverse");

    // Animation detection: glTF channel bindings (TRS or morph weights),
    // skinned payloads, or an FBX file with an animation stack (FBX marks
    // every node animated — the evaluated scene serves the whole tree;
    // conservative and cheap).
    bool anyAnimated = false;
    for (const GeoArchiveNodeData& nd : data.nodes) {
        if (nd.chanTr >= 0 || nd.chanRot >= 0 || nd.chanSc >= 0 ||
            nd.chanWeights >= 0) { anyAnimated = true; break; }
    }
    if (!anyAnimated) {
        for (const GeoArchiveMeshData& md : data.meshes) {
            if (md.skinIndex >= 0) { anyAnimated = true; break; }
        }
    }
    if ((isFbx || isUsd) && data.animTimeEnd > data.animTimeBegin) {
        anyAnimated = true;
    }
    hasAnimation = anyAnimated;
    animTimeBegin = data.animTimeBegin;
    animTimeEnd = data.animTimeEnd;
    stamp("anim");

    // Geometry-loader diagnostics: root normalization presence is the #1
    // suspect for "everything renders giant/black" — dump it at load.
    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO] runtime load fmt=%s nodes=%d meshes=%d anims=%d "
                     "rootMatrix=%s\n",
                     isFbx ? "FBX" : (isUsd ? "USD" : "glTF"),
                     (int)data.nodes.size(),
                     (int)data.meshes.size(), (int)data.anims.size(),
                     data.rootMatrix.size() == 16
                         ? "present"
                         : "ABSENT");
        if (data.rootMatrix.size() == 16) {
            std::fprintf(stderr,
                         "[GEOIO]   rootMatrix diag=(%.4f,%.4f,%.4f)\n",
                         data.rootMatrix[0], data.rootMatrix[5],
                         data.rootMatrix[10]);
        }
        // Per-entry dump is O(nodes) fprintf calls and can dominate the load
        // time of a large assembly when stderr is redirected - opt in only.
        if (std::getenv("NATRON_DEBUG_GEOIO_ENTRIES")) {
            for (std::size_t i = 0; i < data.nodes.size(); ++i) {
                const GeoArchiveNodeData& nd = data.nodes[i];
                std::fprintf(stderr,
                             "[GEOIO]   entry %d '%s' isMesh=%d parent=%d "
                             "hasTrs=%d localDiag=(%.4f,%.4f,%.4f) "
                             "tr=(%.3f,%.3f,%.3f) sc=(%.3f,%.3f,%.3f)\n",
                             (int)i, nd.fullPath.c_str(), nd.isMesh ? 1 : 0,
                             nd.parentIndex, nd.hasTrs ? 1 : 0,
                             nd.localMatrix[0], nd.localMatrix[5],
                             nd.localMatrix[10], nd.translation[0],
                             nd.translation[1], nd.translation[2], nd.scale[0],
                             nd.scale[1], nd.scale[2]);
            }
        }
    }
    return true;
}

NATRON_NAMESPACE_EXIT
