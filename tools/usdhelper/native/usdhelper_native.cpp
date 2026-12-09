#include "pxr/pxr.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usdGeom/mesh.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/curves.h"
#include "pxr/usd/usdGeom/basisCurves.h"
#include "pxr/usd/usdGeom/nurbsCurves.h"
#include "pxr/usd/usdGeom/pointInstancer.h"
#include "pxr/usd/usdGeom/xformCache.h"
#include "pxr/usd/usdGeom/metrics.h"
#include "pxr/usd/usdGeom/primvarsAPI.h"
#include "pxr/usd/usdGeom/tokens.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "pxr/usd/usdGeom/imageable.h"
#include "pxr/usd/usdShade/connectableAPI.h"
#include "pxr/usd/usdShade/materialBindingAPI.h"
#include "pxr/usd/usdShade/material.h"
#include "pxr/usd/usdShade/shader.h"
#include "pxr/usd/usdShade/input.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/usd/usdSkel/skeleton.h"
#include "pxr/usd/usdSkel/root.h"
#include "pxr/usd/usdSkel/bindingAPI.h"
#include "pxr/usd/usdSkel/cache.h"
#include "pxr/usd/usdSkel/skeletonQuery.h"
#include "pxr/usd/usdSkel/skinningQuery.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

using json = nlohmann::json;

struct Buffers {
    std::vector<std::string> chunks;
    std::uint64_t size = 0;

    json addF32(const float* data, std::size_t count) {
        if (!data || count == 0) return json{{"offset", 0}, {"count", 0}, {"type", "f32"}};
        const std::uint64_t off = size;
        chunks.emplace_back(reinterpret_cast<const char*>(data), count * sizeof(float));
        size += count * sizeof(float);
        return json{{"offset", off}, {"count", count}, {"type", "f32"}};
    }

    json addI32(const int* data, std::size_t count) {
        if (!data || count == 0) return json{{"offset", 0}, {"count", 0}, {"type", "i32"}};
        const std::uint64_t off = size;
        chunks.emplace_back(reinterpret_cast<const char*>(data), count * sizeof(int));
        size += count * sizeof(int);
        return json{{"offset", off}, {"count", count}, {"type", "i32"}};
    }

    void writeTo(std::ofstream& out) const {
        for (const std::string& c : chunks) out.write(c.data(), (std::streamsize)c.size());
    }
};

float identityValue(int i) { return (i % 5 == 0) ? 1.0f : 0.0f; }

void matColMajor(const GfMatrix4d& m, float out[16]) {
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = (float)m[i][j];
    }
}

void matIdentity(float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = identityValue(i);
}

void matMul(const float a[16], const float b[16], float out[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + row] * b[col * 4 + k];
            out[col * 4 + row] = s;
        }
    }
}

void rootMatrix(const std::string& upAxis, double metersPerUnit, float out[16]) {
    const float s = (metersPerUnit > 1e-12) ? (float)metersPerUnit : 1.0f;
    if (upAxis == "Z") {
        const float z[16] = { s, 0, 0, 0, 0, 0, -s, 0, 0, s, 0, 0, 0, 0, 0, 1 };
        std::memcpy(out, z, sizeof(z));
        return;
    }
    const float y[16] = { s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1 };
    std::memcpy(out, y, sizeof(y));
}

std::string normSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string absolutePath(const std::string& p) {
    std::error_code ec;
    std::filesystem::path a = std::filesystem::absolute(std::filesystem::path(p), ec);
    if (ec) return normSlashes(p);
    return normSlashes(a.string());
}

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

std::vector<std::string> g_texRoots;
std::unordered_map<std::string, std::string> g_texIndex;
bool g_texBuilt = false;

void texAddDir(const std::string& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (std::filesystem::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::error_code ec2;
        if (it->is_regular_file(ec2)) {
            g_texIndex.emplace(lowerStr(it->path().filename().string()),
                               normSlashes(it->path().string()));
        }
    }
}

void texScanDirs(const std::string& root, int depth, std::set<std::string>& seen) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return;
    const std::string key = lowerStr(std::filesystem::absolute(root, ec).string());
    if (!seen.insert(key).second) return;
    for (std::filesystem::directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::error_code ec2;
        if (!it->is_directory(ec2)) continue;
        const std::string nm = lowerStr(it->path().filename().string());
        if (nm == "textures") texAddDir(it->path().string());
        else if (depth < 2) texScanDirs(it->path().string(), depth + 1, seen);
    }
}

void buildTextureIndex() {
    if (g_texBuilt) return;
    g_texBuilt = true;
    std::set<std::string> seen;
    for (const std::string& r : g_texRoots) {
        if (r.empty()) continue;
        texAddDir(r);
        texAddDir((std::filesystem::path(r) / "textures").string());
        texScanDirs(r, 0, seen);
    }
}

std::string lookupTexture(const std::string& basename) {
    if (basename.empty()) return std::string();
    buildTextureIndex();
    auto it = g_texIndex.find(lowerStr(std::filesystem::path(basename).filename().string()));
    return (it != g_texIndex.end()) ? it->second : std::string();
}

void configureTextureSearch(const std::string& inputPath) {
    g_texRoots.clear();
    g_texIndex.clear();
    g_texBuilt = false;
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::absolute(std::filesystem::path(inputPath), ec);
    std::filesystem::path base = abs.parent_path();
    if (!base.empty()) g_texRoots.push_back(base.string());
    std::filesystem::path parent = base.parent_path();
    if (!parent.empty() && parent != base) g_texRoots.push_back(parent.string());
    const char* env = std::getenv("NATRON_USD_TEXTURE_PATH");
    if (env && *env) {
        std::string e(env);
#ifdef _WIN32
        const char sep = ';';
#else
        const char sep = ':';
#endif
        std::string cur;
        for (char c : e) {
            if (c == sep) {
                if (!cur.empty()) g_texRoots.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty()) g_texRoots.push_back(cur);
    }
}

std::string resolveAsset(const std::string& p, const std::string& baseDir) {
    if (p.empty()) return std::string();
    std::filesystem::path path(p);
    if (path.is_relative()) path = std::filesystem::path(baseDir) / path;
    std::error_code ec;
    std::filesystem::path n = std::filesystem::weakly_canonical(path, ec);
    if (ec) n = path.lexically_normal();
    std::error_code ex;
    if (std::filesystem::exists(n, ex)) return normSlashes(n.string());
    const std::string hit = lookupTexture(path.filename().string());
    if (!hit.empty()) return hit;
    return normSlashes(n.string());
}

bool numFromValue(const VtValue& v, double& out) {
    if (v.IsHolding<float>()) { out = v.UncheckedGet<float>(); return true; }
    if (v.IsHolding<double>()) { out = v.UncheckedGet<double>(); return true; }
    if (v.IsHolding<int>()) { out = (double)v.UncheckedGet<int>(); return true; }
    if (v.IsHolding<unsigned int>()) { out = (double)v.UncheckedGet<unsigned int>(); return true; }
    return false;
}

bool hasNormalToken(const std::string& file) {
    std::string b = std::filesystem::path(file).filename().string();
    std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return b.find("normal") != std::string::npos || b.find("_nrm") != std::string::npos ||
           b.find("norm_") != std::string::npos || b.find("_norm") != std::string::npos ||
           b.find("bump") != std::string::npos;
}

bool envFalse(const char* name) {
    const char* v = std::getenv(name);
    if (!v || !*v) return false;
    std::string s(v);
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s == "0" || s == "off" || s == "none" || s == "false" || s == "no";
}

int envInt(const char* name, int def) {
    const char* v = std::getenv(name);
    if (!v || !*v) return def;
    try { return std::stoi(std::string(v)); } catch (...) { return def; }
}

struct SubdivMesh {
    std::vector<double> verts;
    std::vector<int> cv;
    std::vector<int> fsize;
    std::vector<double> cuv;
    std::vector<double> ccol;
    // Optional dense per-vertex skin weights (N * wdim). Refined through the
    // same Catmull-Clark topology rules as the positions so a subdivision
    // surface can be skinned on its REFINED vertices (subdivide -> skin),
    // which is the correct deformer order for UsdSkel + subdivision.
    std::vector<double> w;
    int wdim = 0;
};

void subdivOnce(SubdivMesh& m, const std::unordered_set<std::uint64_t>* sharp) {
    const int N = (int)(m.verts.size() / 3);
    const int C = (int)m.cv.size();
    const int F = (int)m.fsize.size();
    if (N <= 0 || C <= 0 || F <= 0) return;

    std::vector<int> cstart((std::size_t)F, 0);
    std::vector<int> fofc((std::size_t)C, 0);
    {
        int off = 0;
        for (int f = 0; f < F; ++f) {
            cstart[f] = off;
            const int c = m.fsize[f];
            for (int k = 0; k < c && off < C; ++k) fofc[off++] = f;
        }
    }

    std::vector<double> fp((std::size_t)F * 3, 0.0);
    for (int i = 0; i < C; ++i) {
        const int v = m.cv[i];
        double* p = &fp[(std::size_t)fofc[i] * 3];
        p[0] += m.verts[(std::size_t)v * 3 + 0];
        p[1] += m.verts[(std::size_t)v * 3 + 1];
        p[2] += m.verts[(std::size_t)v * 3 + 2];
    }
    for (int f = 0; f < F; ++f) {
        const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
        fp[(std::size_t)f * 3 + 0] *= inv;
        fp[(std::size_t)f * 3 + 1] *= inv;
        fp[(std::size_t)f * 3 + 2] *= inv;
    }

    struct EdgeRef { std::uint64_t key; int corner; };
    std::vector<EdgeRef> refs((std::size_t)C);
    for (int i = 0; i < C; ++i) {
        const int f = fofc[i];
        const int c = m.fsize[f];
        const int within = i - cstart[f];
        const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
        const int v0 = m.cv[i];
        const int v1 = m.cv[nxt];
        const int lo = std::min(v0, v1);
        const int hi = std::max(v0, v1);
        refs[i].key = (std::uint64_t)lo * (std::uint64_t)N + (std::uint64_t)hi;
        refs[i].corner = i;
    }
    std::sort(refs.begin(), refs.end(),
              [](const EdgeRef& a, const EdgeRef& b) { return a.key < b.key; });

    std::vector<int> edgeOf((std::size_t)C, 0);
    std::vector<int> ea, eb, ecount;
    std::vector<double> fps;
    std::vector<std::uint64_t> ekey;
    ea.reserve((std::size_t)C);
    eb.reserve((std::size_t)C);
    ecount.reserve((std::size_t)C);
    fps.reserve((std::size_t)C * 3);
    ekey.reserve((std::size_t)C);
    for (std::size_t s = 0; s < refs.size();) {
        std::size_t e = s;
        while (e < refs.size() && refs[e].key == refs[s].key) ++e;
        const std::uint64_t key = refs[s].key;
        const int eid = (int)ea.size();
        ea.push_back((int)(key / (std::uint64_t)N));
        eb.push_back((int)(key % (std::uint64_t)N));
        ecount.push_back((int)(e - s));
        ekey.push_back(key);
        fps.push_back(0.0);
        fps.push_back(0.0);
        fps.push_back(0.0);
        double* dst = &fps[(std::size_t)eid * 3];
        for (std::size_t t = s; t < e; ++t) {
            const int i = refs[t].corner;
            edgeOf[i] = eid;
            const double* pf = &fp[(std::size_t)fofc[i] * 3];
            dst[0] += pf[0];
            dst[1] += pf[1];
            dst[2] += pf[2];
        }
        s = e;
    }
    const int E = (int)ea.size();

    std::vector<char> esharp((std::size_t)E, 0);
    std::vector<double> ep((std::size_t)E * 3, 0.0);
    for (int ed = 0; ed < E; ++ed) {
        const double* va = &m.verts[(std::size_t)ea[ed] * 3];
        const double* vb = &m.verts[(std::size_t)eb[ed] * 3];
        const double mx = (va[0] + vb[0]) * 0.5;
        const double my = (va[1] + vb[1]) * 0.5;
        const double mz = (va[2] + vb[2]) * 0.5;
        double x, y, z;
        if (ecount[ed] == 2) {
            const double* pf = &fps[(std::size_t)ed * 3];
            x = (pf[0] + va[0] + vb[0]) * 0.25;
            y = (pf[1] + va[1] + vb[1]) * 0.25;
            z = (pf[2] + va[2] + vb[2]) * 0.25;
        } else if (ecount[ed] <= 1) {
            x = mx; y = my; z = mz;
        } else {
            const double den = (double)ecount[ed] + 2.0;
            const double* pf = &fps[(std::size_t)ed * 3];
            x = (pf[0] + va[0] + vb[0]) / den;
            y = (pf[1] + va[1] + vb[1]) / den;
            z = (pf[2] + va[2] + vb[2]) / den;
        }
        if (sharp && sharp->find(ekey[ed]) != sharp->end()) {
            esharp[ed] = 1;
            x = mx; y = my; z = mz;
        }
        ep[(std::size_t)ed * 3 + 0] = x;
        ep[(std::size_t)ed * 3 + 1] = y;
        ep[(std::size_t)ed * 3 + 2] = z;
    }

    std::vector<double> newV = m.verts;
    std::vector<double> sumFp((std::size_t)N * 3, 0.0);
    std::vector<double> sumMid((std::size_t)N * 3, 0.0);
    std::vector<double> bsum((std::size_t)N * 3, 0.0);
    std::vector<double> ssum((std::size_t)N * 3, 0.0);
    std::vector<double> cntFp((std::size_t)N, 0.0);
    std::vector<double> cntMid((std::size_t)N, 0.0);
    std::vector<double> bcount((std::size_t)N, 0.0);
    std::vector<double> scount((std::size_t)N, 0.0);

    for (int i = 0; i < C; ++i) {
        const int v = m.cv[i];
        const double* pf = &fp[(std::size_t)fofc[i] * 3];
        sumFp[(std::size_t)v * 3 + 0] += pf[0];
        sumFp[(std::size_t)v * 3 + 1] += pf[1];
        sumFp[(std::size_t)v * 3 + 2] += pf[2];
        cntFp[v] += 1.0;
    }
    for (int ed = 0; ed < E; ++ed) {
        const int a = ea[ed];
        const int b = eb[ed];
        const double* va = &m.verts[(std::size_t)a * 3];
        const double* vb = &m.verts[(std::size_t)b * 3];
        const double mx = (va[0] + vb[0]) * 0.5;
        const double my = (va[1] + vb[1]) * 0.5;
        const double mz = (va[2] + vb[2]) * 0.5;
        for (int pass = 0; pass < 2; ++pass) {
            const int v = pass == 0 ? a : b;
            const double* other = pass == 0 ? vb : va;
            sumMid[(std::size_t)v * 3 + 0] += mx;
            sumMid[(std::size_t)v * 3 + 1] += my;
            sumMid[(std::size_t)v * 3 + 2] += mz;
            cntMid[v] += 1.0;
            if (ecount[ed] <= 1) {
                bsum[(std::size_t)v * 3 + 0] += other[0];
                bsum[(std::size_t)v * 3 + 1] += other[1];
                bsum[(std::size_t)v * 3 + 2] += other[2];
                bcount[v] += 1.0;
            }
            if (esharp[ed]) {
                ssum[(std::size_t)v * 3 + 0] += other[0];
                ssum[(std::size_t)v * 3 + 1] += other[1];
                ssum[(std::size_t)v * 3 + 2] += other[2];
                scount[v] += 1.0;
            }
        }
    }

    for (int v = 0; v < N; ++v) {
        const double px = m.verts[(std::size_t)v * 3 + 0];
        const double py = m.verts[(std::size_t)v * 3 + 1];
        const double pz = m.verts[(std::size_t)v * 3 + 2];
        if (cntMid[v] > 0.0 && bcount[v] == 0.0) {
            const double n = cntMid[v];
            const double invCf = 1.0 / std::max(1.0, cntFp[v]);
            const double qx = sumFp[(std::size_t)v * 3 + 0] * invCf;
            const double qy = sumFp[(std::size_t)v * 3 + 1] * invCf;
            const double qz = sumFp[(std::size_t)v * 3 + 2] * invCf;
            const double rx = sumMid[(std::size_t)v * 3 + 0] / n;
            const double ry = sumMid[(std::size_t)v * 3 + 1] / n;
            const double rz = sumMid[(std::size_t)v * 3 + 2] / n;
            newV[(std::size_t)v * 3 + 0] = (qx + 2.0 * rx + (n - 3.0) * px) / n;
            newV[(std::size_t)v * 3 + 1] = (qy + 2.0 * ry + (n - 3.0) * py) / n;
            newV[(std::size_t)v * 3 + 2] = (qz + 2.0 * rz + (n - 3.0) * pz) / n;
        }
        if (bcount[v] == 2.0) {
            newV[(std::size_t)v * 3 + 0] = 0.75 * px + 0.125 * bsum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.75 * py + 0.125 * bsum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.75 * pz + 0.125 * bsum[(std::size_t)v * 3 + 2];
        } else if (bcount[v] == 1.0) {
            newV[(std::size_t)v * 3 + 0] = 0.5 * px + 0.5 * bsum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.5 * py + 0.5 * bsum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.5 * pz + 0.5 * bsum[(std::size_t)v * 3 + 2];
        }
        if (scount[v] == 2.0) {
            newV[(std::size_t)v * 3 + 0] = 0.75 * px + 0.125 * ssum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.75 * py + 0.125 * ssum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.75 * pz + 0.125 * ssum[(std::size_t)v * 3 + 2];
        } else if (scount[v] >= 3.0) {
            newV[(std::size_t)v * 3 + 0] = px;
            newV[(std::size_t)v * 3 + 1] = py;
            newV[(std::size_t)v * 3 + 2] = pz;
        }
    }

    std::vector<double> allv;
    allv.reserve(((std::size_t)N + (std::size_t)E + (std::size_t)F) * 3);
    allv.insert(allv.end(), newV.begin(), newV.end());
    allv.insert(allv.end(), ep.begin(), ep.end());
    allv.insert(allv.end(), fp.begin(), fp.end());

    std::vector<int> ncv((std::size_t)C * 4, 0);
    for (int i = 0; i < C; ++i) {
        const int f = fofc[i];
        const int c = m.fsize[f];
        const int within = i - cstart[f];
        const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
        ncv[(std::size_t)i * 4 + 0] = m.cv[i];
        ncv[(std::size_t)i * 4 + 1] = N + edgeOf[i];
        ncv[(std::size_t)i * 4 + 2] = N + E + f;
        ncv[(std::size_t)i * 4 + 3] = N + edgeOf[prv];
    }
    std::vector<int> nfsize((std::size_t)C, 4);

    std::vector<double> nuv;
    if (!m.cuv.empty()) {
        std::vector<double> fuv((std::size_t)F * 2, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            fuv[(std::size_t)f * 2 + 0] += m.cuv[(std::size_t)i * 2 + 0];
            fuv[(std::size_t)f * 2 + 1] += m.cuv[(std::size_t)i * 2 + 1];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            fuv[(std::size_t)f * 2 + 0] *= inv;
            fuv[(std::size_t)f * 2 + 1] *= inv;
        }
        nuv.assign((std::size_t)C * 8, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            const int c = m.fsize[f];
            const int within = i - cstart[f];
            const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
            const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
            const double* uv = &m.cuv[(std::size_t)i * 2];
            const double* uvn = &m.cuv[(std::size_t)nxt * 2];
            const double* uvp = &m.cuv[(std::size_t)prv * 2];
            double* o = &nuv[(std::size_t)i * 8];
            o[0] = uv[0];
            o[1] = uv[1];
            o[2] = (uv[0] + uvn[0]) * 0.5;
            o[3] = (uv[1] + uvn[1]) * 0.5;
            o[4] = fuv[(std::size_t)f * 2 + 0];
            o[5] = fuv[(std::size_t)f * 2 + 1];
            o[6] = (uvp[0] + uv[0]) * 0.5;
            o[7] = (uvp[1] + uv[1]) * 0.5;
        }
    }

    std::vector<double> ncol;
    if (!m.ccol.empty()) {
        std::vector<double> fcl((std::size_t)F * 3, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            fcl[(std::size_t)f * 3 + 0] += m.ccol[(std::size_t)i * 3 + 0];
            fcl[(std::size_t)f * 3 + 1] += m.ccol[(std::size_t)i * 3 + 1];
            fcl[(std::size_t)f * 3 + 2] += m.ccol[(std::size_t)i * 3 + 2];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            fcl[(std::size_t)f * 3 + 0] *= inv;
            fcl[(std::size_t)f * 3 + 1] *= inv;
            fcl[(std::size_t)f * 3 + 2] *= inv;
        }
        ncol.assign((std::size_t)C * 12, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            const int c = m.fsize[f];
            const int within = i - cstart[f];
            const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
            const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
            const double* col = &m.ccol[(std::size_t)i * 3];
            const double* coln = &m.ccol[(std::size_t)nxt * 3];
            const double* colp = &m.ccol[(std::size_t)prv * 3];
            double* o = &ncol[(std::size_t)i * 12];
            for (int k = 0; k < 3; ++k) {
                o[k] = col[k];
                o[3 + k] = (col[k] + coln[k]) * 0.5;
                o[6 + k] = fcl[(std::size_t)f * 3 + k];
                o[9 + k] = (colp[k] + col[k]) * 0.5;
            }
        }
    }

    // Dense skin weights: refine with the SAME topology/order as positions.
    std::vector<double> newW;
    const int WD = m.wdim;
    if (WD > 0 && m.w.size() == (std::size_t)N * (std::size_t)WD) {
        std::vector<double> fw((std::size_t)F * (std::size_t)WD, 0.0);
        for (int i = 0; i < C; ++i) {
            const int v = m.cv[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                fw[f * WD + d] += m.w[(std::size_t)v * WD + d];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            for (int d = 0; d < WD; ++d) fw[(std::size_t)f * WD + d] *= inv;
        }
        std::vector<double> fwEdge((std::size_t)E * (std::size_t)WD, 0.0);
        for (int i = 0; i < C; ++i) {
            const int ed = edgeOf[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                fwEdge[(std::size_t)ed * WD + d] += fw[f * WD + d];
        }
        std::vector<double> ew((std::size_t)E * (std::size_t)WD, 0.0);
        std::vector<double> midW((std::size_t)E * (std::size_t)WD, 0.0);
        for (int ed = 0; ed < E; ++ed) {
            const std::size_t ai = (std::size_t)ea[ed] * WD;
            const std::size_t bi = (std::size_t)eb[ed] * WD;
            for (int d = 0; d < WD; ++d) {
                const double wa = m.w[ai + d];
                const double wb = m.w[bi + d];
                const double mid = (wa + wb) * 0.5;
                midW[(std::size_t)ed * WD + d] = mid;
                double x;
                if (ecount[ed] == 2) {
                    x = (fwEdge[(std::size_t)ed * WD + d] + wa + wb) * 0.25;
                } else if (ecount[ed] <= 1) {
                    x = mid;
                } else {
                    x = (fwEdge[(std::size_t)ed * WD + d] + wa + wb) /
                        ((double)ecount[ed] + 2.0);
                }
                ew[(std::size_t)ed * WD + d] = x;
            }
        }
        std::vector<double> newVw(m.w.begin(), m.w.end());
        std::vector<double> sumFpW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> sumMidW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> bsumW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> cntFpW((std::size_t)N, 0.0);
        std::vector<double> cntMidW((std::size_t)N, 0.0);
        std::vector<double> bcountW((std::size_t)N, 0.0);
        for (int i = 0; i < C; ++i) {
            const int v = m.cv[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                sumFpW[(std::size_t)v * WD + d] += fw[f * WD + d];
            cntFpW[v] += 1.0;
        }
        for (int ed = 0; ed < E; ++ed) {
            const int a = ea[ed];
            const int b = eb[ed];
            for (int pass = 0; pass < 2; ++pass) {
                const int v = pass == 0 ? a : b;
                const int o = pass == 0 ? b : a;
                for (int d = 0; d < WD; ++d) {
                    sumMidW[(std::size_t)v * WD + d] += midW[(std::size_t)ed * WD + d];
                    if (ecount[ed] <= 1)
                        bsumW[(std::size_t)v * WD + d] += m.w[(std::size_t)o * WD + d];
                }
                cntMidW[v] += 1.0;
                if (ecount[ed] <= 1) bcountW[v] += 1.0;
            }
        }
        for (int v = 0; v < N; ++v) {
            const std::size_t vi = (std::size_t)v * WD;
            const double pw0 = cntMidW[v];
            if (pw0 > 0.0 && bcountW[v] == 0.0) {
                const double invCf = 1.0 / std::max(1.0, cntFpW[v]);
                for (int d = 0; d < WD; ++d) {
                    const double q = sumFpW[vi + d] * invCf;
                    const double r = sumMidW[vi + d] / pw0;
                    newVw[vi + d] = (q + 2.0 * r + (pw0 - 3.0) * m.w[vi + d]) / pw0;
                }
            }
            if (bcountW[v] == 2.0) {
                for (int d = 0; d < WD; ++d)
                    newVw[vi + d] = 0.75 * m.w[vi + d] + 0.125 * bsumW[vi + d];
            } else if (bcountW[v] == 1.0) {
                for (int d = 0; d < WD; ++d)
                    newVw[vi + d] = 0.5 * m.w[vi + d] + 0.5 * bsumW[vi + d];
            }
        }
        newW.resize(((std::size_t)N + (std::size_t)E + (std::size_t)F) * WD);
        std::copy(newVw.begin(), newVw.end(), newW.begin());
        std::copy(ew.begin(), ew.end(),
                  newW.begin() + (std::size_t)N * WD);
        std::copy(fw.begin(), fw.end(),
                  newW.begin() + ((std::size_t)N + (std::size_t)E) * WD);
    }

    m.verts.swap(allv);
    m.cv.swap(ncv);
    m.fsize.swap(nfsize);
    m.cuv.swap(nuv);
    m.ccol.swap(ncol);
    if (!newW.empty()) m.w.swap(newW);
}

// Reduce a dense per-vertex weight matrix (n * J) to the top-4 influences,
// normalized. Deterministic tie-break by joint index.
void denseTop4(const std::vector<double>& W, int n, int J,
               std::vector<int>& idx4, std::vector<float>& wt4) {
    idx4.assign((std::size_t)std::max(0, n) * 4, 0);
    wt4.assign((std::size_t)std::max(0, n) * 4, 0.0f);
    if (J <= 0 || n <= 0) return;
    std::vector<std::pair<double, int>> cand;
    cand.reserve((std::size_t)J);
    for (int v = 0; v < n; ++v) {
        cand.clear();
        const std::size_t base = (std::size_t)v * (std::size_t)J;
        double sum = 0.0;
        for (int j = 0; j < J; ++j) {
            const double w = W[base + j];
            if (w > 0.0) { cand.push_back(std::make_pair(w, j)); sum += w; }
        }
        if (sum <= 0.0) continue;
        std::partial_sort(cand.begin(),
                          cand.begin() + std::min<std::size_t>(4, cand.size()),
                          cand.end(),
                          [](const std::pair<double, int>& a,
                             const std::pair<double, int>& b) {
                              if (a.first != b.first) return a.first > b.first;
                              return a.second < b.second;
                          });
        const std::size_t k = std::min<std::size_t>(4, cand.size());
        for (std::size_t t = 0; t < k; ++t) {
            idx4[(std::size_t)v * 4 + t] = cand[t].second;
            wt4[(std::size_t)v * 4 + t] = (float)(cand[t].first / sum);
        }
    }
}

// Linear blend skinning of refined points: p' = sum_k w_k * X[j_k] * (G * p),
// then convert skeleton space -> mesh local. xord is in binding-joint order,
// matching the indices from ComputeVaryingJointInfluences.
void skinRefinedVerts(std::vector<double>& P, int n,
                      const std::vector<int>& idx4, const std::vector<float>& wt4,
                      const std::vector<GfMatrix4d>& xord, const GfMatrix4d& G,
                      const GfMatrix4d& conv) {
    if (n <= 0) return;
    const int nj = (int)xord.size();
    for (int v = 0; v < n; ++v) {
        const GfVec3d p0 = G.TransformAffine(
            GfVec3d(P[(std::size_t)v * 3 + 0], P[(std::size_t)v * 3 + 1],
                    P[(std::size_t)v * 3 + 2]));
        GfVec3d acc(0.0);
        double ws = 0.0;
        for (int k = 0; k < 4; ++k) {
            const float w = wt4[(std::size_t)v * 4 + k];
            if (w <= 0.0f) continue;
            const int j = idx4[(std::size_t)v * 4 + k];
            if (j < 0 || j >= nj) continue;
            acc += xord[(std::size_t)j].TransformAffine(p0) * (double)w;
            ws += (double)w;
        }
        if (ws > 1e-8 && std::abs(ws - 1.0) > 1e-4) acc /= ws;
        const GfVec3d q = conv.Transform(acc);
        P[(std::size_t)v * 3 + 0] = q[0];
        P[(std::size_t)v * 3 + 1] = q[1];
        P[(std::size_t)v * 3 + 2] = q[2];
    }
}

struct Emitter {
    UsdStageRefPtr stage;
    UsdTimeCode tc;
    std::string baseDir;
    std::string upAxis = "Y";
    double metersPerUnit = 1.0;
    double tps = 24.0;
    Buffers buffers;

    json nodes = json::array();
    json meshes = json::array();
    json materials = json::array();
    json cameras = json::array();
    json lights = json::array();
    json sceneObjects = json::array();
    std::unordered_map<std::string, int> matByPath;

    json instancers = json::array();

    float localMatrix[16];
    bool localMatrixValid = false;
    bool subdivEnabled = true;
    bool keepGuides = false;
    std::set<std::string> protoRoots;
    std::unordered_set<std::size_t> curveSigs;
    std::vector<double> allAnimTimes;

    void loadLocalMatrix(const UsdPrim& prim) {
        matIdentity(localMatrix);
        UsdGeomXformable x(prim);
        if (x) {
            GfMatrix4d m;
            bool resets = false;
            if (x.GetLocalTransformation(&m, &resets, tc)) matColMajor(m, localMatrix);
        }
        localMatrixValid = true;
    }

    bool subtreeHasGeo(const UsdPrim& prim) {
        if (prim.IsA<UsdGeomMesh>() || prim.IsA<UsdGeomPointInstancer>() ||
            prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            return true;
        }
        for (const UsdPrim& c : prim.GetChildren()) {
            if (subtreeHasGeo(c)) return true;
        }
        return false;
    }

    json buildNodeAnim(const UsdPrim& prim, bool& ok) {
        ok = false;
        UsdGeomXformable x(prim);
        if (!x) return json();
        std::set<double> tset;
        bool resets = false;
        for (const UsdGeomXformOp& op : x.GetOrderedXformOps(&resets)) {
            std::vector<double> s;
            op.GetAttr().GetTimeSamples(&s);
            tset.insert(s.begin(), s.end());
        }
        if (tset.size() < 2) return json();
        std::vector<double> times(tset.begin(), tset.end());
        const double tps_ = (tps > 1e-9) ? tps : 24.0;
        std::vector<float> mats;
        mats.reserve(times.size() * 16);
        for (double t : times) {
            GfMatrix4d m;
            bool r = false;
            if (!x.GetLocalTransformation(&m, &r, UsdTimeCode(t))) return json();
            float c[16];
            matColMajor(m, c);
            for (int i = 0; i < 16; ++i) mats.push_back(c[i]);
        }
        json a;
        a["times"] = json::array();
        for (double t : times) {
            a["times"].push_back(t / tps_);
            allAnimTimes.push_back(t / tps_);
        }
        a["matrices"] = buffers.addF32(mats.data(), mats.size());
        ok = true;
        return a;
    }

    int addNode(const UsdPrim& prim, int parent, bool isMesh = false,
                int meshIndex = -1, bool isInstancer = false,
                int instancerIndex = -1,
                const std::string& role = std::string()) {
        loadLocalMatrix(prim);
        json n;
        n["path"] = prim.GetPath().GetString();
        n["name"] = prim.GetName().GetString();
        n["parent"] = parent;
        n["isMesh"] = isMesh;
        n["meshIndex"] = meshIndex;
        n["isInstancer"] = isInstancer;
        n["instancerIndex"] = instancerIndex;
        n["role"] = role;
        n["hasTrs"] = false;
        n["matrix"] = json::array();
        for (int i = 0; i < 16; ++i) n["matrix"].push_back(localMatrix[i]);
        n["chanTr"] = -1;
        n["chanRot"] = -1;
        n["chanSc"] = -1;
        n["chanWeights"] = -1;
        bool hasAnim = false;
        json anim = buildNodeAnim(prim, hasAnim);
        if (hasAnim) n["anim"] = anim;
        nodes.push_back(n);
        return (int)nodes.size() - 1;
    }

    int materialFor(const UsdPrim& prim) {
        UsdShadeMaterial mat;
        try {
            UsdShadeMaterialBindingAPI binding(prim);
            mat = binding.ComputeBoundMaterial();
        } catch (...) {
            mat = UsdShadeMaterial();
        }
        if (!mat) return -1;
        const std::string key = mat.GetPrim().GetPath().GetString();
        auto it = matByPath.find(key);
        if (it != matByPath.end()) return it->second;

        json m;
        m["present"] = true;
        m["name"] = mat.GetPrim().GetName().GetString();
        m["baseColor"] = json::array({0.8, 0.8, 0.8});
        m["roughness"] = 0.5;
        m["metallic"] = 0.0;
        m["specular"] = 0.5;
        m["emission"] = json::array({1.0, 1.0, 1.0});
        m["emissionStrength"] = 0.0;
        m["transmission"] = 0.0;
        m["ior"] = 1.45;
        m["opacity"] = 1.0;
        m["textureUsesAlpha"] = false;
        m["baseColorFromVertexColor"] = false;
        m["roughnessMapChannel"] = 1;
        m["metallicMapChannel"] = 2;
        m["ormMetallicEnabled"] = true;

        UsdShadeShader shader;
        try {
            shader = mat.ComputeSurfaceSource();
        } catch (...) {
            shader = UsdShadeShader();
        }
        if (shader) {
            auto hasConnection = [&](UsdShadeInput in) -> bool {
                if (!in) return false;
                UsdShadeConnectableAPI source;
                TfToken sourceName;
                UsdShadeAttributeType sourceType;
                return in.GetConnectedSource(&source, &sourceName, &sourceType);
            };
            auto connectedShader = [&](UsdShadeInput in, UsdShadeShader& src, TfToken& outName) -> bool {
                if (!in) return false;
                UsdShadeConnectableAPI source;
                UsdShadeAttributeType sourceType;
                if (!in.GetConnectedSource(&source, &outName, &sourceType)) return false;
                if (!source) return false;
                src = UsdShadeShader(source.GetPrim());
                return (bool)src;
            };
            auto texturePath = [&](UsdShadeInput in, std::string& out, int& channel) -> bool {
                UsdShadeShader src;
                TfToken outName;
                if (!connectedShader(in, src, outName)) return false;
                TfToken id;
                if (!src.GetIdAttr().Get(&id)) return false;
                if (id != TfToken("UsdUVTexture")) return false;
                UsdShadeInput file = src.GetInput(TfToken("file"));
                if (!file) return false;
                VtValue v;
                if (!file.Get(&v, tc) || !v.IsHolding<SdfAssetPath>()) return false;
                const SdfAssetPath& a = v.UncheckedGet<SdfAssetPath>();
                std::string p = a.GetResolvedPath();
                if (p.empty()) p = a.GetAssetPath();
                out = resolveAsset(p, baseDir);
                const std::string n = outName.GetString();
                channel = (n == "r") ? 0 : (n == "g") ? 1 : (n == "b") ? 2 : -1;
                return !out.empty();
            };
            auto getFloat = [&](const char* name, double& out) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                return numFromValue(v, out);
            };
            auto getVec3 = [&](const char* name, float out[3]) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                if (v.IsHolding<GfVec3f>()) {
                    const GfVec3f& c = v.UncheckedGet<GfVec3f>();
                    out[0] = c[0]; out[1] = c[1]; out[2] = c[2];
                    return true;
                }
                return false;
            };
            auto getAsset = [&](const char* name, std::string& out) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                if (v.IsHolding<SdfAssetPath>()) {
                    const SdfAssetPath& a = v.UncheckedGet<SdfAssetPath>();
                    std::string p = a.GetResolvedPath();
                    if (p.empty()) p = a.GetAssetPath();
                    out = resolveAsset(p, baseDir);
                    return !out.empty();
                }
                return false;
            };

            UsdShadeInput diffuse = shader.GetInput(TfToken("diffuseColor"));
            UsdShadeShader diffuseSrc;
            TfToken diffuseOut;
            bool diffuseConnected = hasConnection(diffuse);
            if (diffuseConnected) connectedShader(diffuse, diffuseSrc, diffuseOut);
            bool diffuseHandled = false;
            if (diffuseConnected) {
                TfToken id;
                if (diffuseSrc.GetIdAttr().Get(&id) && id == TfToken("UsdPrimvarReader_float3")) {
                    UsdShadeInput varIn = diffuseSrc.GetInput(TfToken("varname"));
                    VtValue varVal;
                    if (varIn && varIn.Get(&varVal, tc) &&
                        (varVal.IsHolding<std::string>() &&
                         varVal.UncheckedGet<std::string>() == "displayColor")) {
                        m["baseColorFromVertexColor"] = true;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                        diffuseHandled = true;
                    }
                }
                if (!diffuseHandled) {
                    std::string p;
                    int ch = -1;
                    if (texturePath(diffuse, p, ch)) {
                        m["diffuseMapPath"] = p;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                        diffuseHandled = true;
                    }
                }
            }
            if (!diffuseHandled && !diffuseConnected) {
                float c[3];
                if (getVec3("diffuseColor", c)) {
                    m["baseColor"] = json::array({c[0], c[1], c[2]});
                } else {
                    std::string p;
                    if (getAsset("diffuseColor", p)) {
                        m["diffuseMapPath"] = p;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                    }
                }
            }

            double d = 0.0;
            UsdShadeInput rough = shader.GetInput(TfToken("roughness"));
            std::string p;
            int ch = -1;
            if (texturePath(rough, p, ch)) {
                m["metallicRoughnessMapPath"] = p;
                m["roughnessMapChannel"] = (ch >= 0) ? ch : 1;
            } else if (getFloat("roughness", d)) {
                m["roughness"] = d;
            }
            UsdShadeInput metal = shader.GetInput(TfToken("metallic"));
            if (texturePath(metal, p, ch)) {
                m["metallicRoughnessMapPath"] = p;
                m["metallicMapChannel"] = (ch >= 0) ? ch : 2;
            } else if (getFloat("metallic", d)) {
                m["metallic"] = d;
            }
            if (getFloat("specular", d)) m["specular"] = d;
            if (getFloat("ior", d)) m["ior"] = d;
            UsdShadeInput opacity = shader.GetInput(TfToken("opacity"));
            if (texturePath(opacity, p, ch)) {
                m["opacityMapPath"] = p;
            } else if (getFloat("opacity", d)) {
                m["opacity"] = d;
            }
            float c[3];
            if (getVec3("emissiveColor", c)) {
                m["emission"] = json::array({c[0], c[1], c[2]});
                if (c[0] > 0.0f || c[1] > 0.0f || c[2] > 0.0f) m["emissionStrength"] = 1.0;
            }
            std::string npath;
            int nch = -1;
            if (texturePath(shader.GetInput(TfToken("normal")), npath, nch) &&
                hasNormalToken(npath)) {
                m["normalMapPath"] = npath;
            }
        }

        const int idx = (int)materials.size();
        materials.push_back(m);
        matByPath[key] = idx;
        return idx;
    }

    bool getPrimvar(const UsdPrim& prim, const char* name, VtValue& out) {
        UsdGeomPrimvarsAPI api(prim);
        UsdGeomPrimvar pv = api.GetPrimvar(TfToken(name));
        if (!pv) return false;
        return pv.ComputeFlattened(&out, tc);
    }

    int subdivLevel(const UsdGeomMesh& mesh) const {
        if (!subdivEnabled) return 0;
        TfToken scheme;
        if (!mesh.GetSubdivisionSchemeAttr().Get(&scheme, tc)) return 0;
        if (scheme != UsdGeomTokens->catmullClark && scheme != UsdGeomTokens->loop) return 0;
        if (envFalse("NATRON_USD_SUBDIV")) return 0;
        int level = envInt("NATRON_USD_SUBDIV_LEVEL", 1);
        UsdAttribute a = mesh.GetPrim().GetAttribute(TfToken("refineLevel"));
        if (a) {
            int v = 0;
            if (a.Get(&v, tc) && v > 0) level = v;
        }
        if (level < 0) level = 0;
        if (level > 3) level = 3;
        return level;
    }

    void buildSharpKeys(const UsdGeomMesh& mesh, int N,
                        std::unordered_set<std::uint64_t>& out) const {
        if (envFalse("NATRON_USD_SUBDIV_CREASES")) return;
        VtArray<int> ci, cl;
        VtArray<float> cs;
        if (!mesh.GetCreaseIndicesAttr().Get(&ci, tc) ||
            !mesh.GetCreaseLengthsAttr().Get(&cl, tc) ||
            !mesh.GetCreaseSharpnessesAttr().Get(&cs, tc)) {
            return;
        }
        std::size_t pos = 0;
        const std::size_t nc = std::min(cl.size(), cs.size());
        for (std::size_t i = 0; i < nc; ++i) {
            const int L = cl[i];
            if ((double)cs[i] >= 1.0) {
                for (int j = 0; j + 1 < L; ++j) {
                    const std::size_t p = pos + (std::size_t)j;
                    if (p + 1 >= ci.size()) break;
                    const int a = ci[p];
                    const int b = ci[p + 1];
                    if (a != b && a >= 0 && a < N && b >= 0 && b < N) {
                        const int lo = std::min(a, b);
                        const int hi = std::max(a, b);
                        out.insert((std::uint64_t)lo * (std::uint64_t)N +
                                   (std::uint64_t)hi);
                    }
                }
            }
            pos += (std::size_t)std::max(0, L);
        }
    }

    bool emplaceCornerPrimvar(const UsdPrim& prim, const char* name, int comps,
                              bool leftHanded, std::size_t numVerts,
                              const std::vector<int>& faceCounts,
                              const std::vector<int>& indices,
                              std::vector<double>& out, double dflt) {
        VtValue v;
        if (!getPrimvar(prim, name, v)) return false;
        out.assign((std::size_t)indices.size() * (std::size_t)comps, dflt);
        std::size_t off = 0;
        if (comps == 2 && v.IsHolding<VtArray<GfVec2f>>()) {
            const VtArray<GfVec2f>& vals = v.UncheckedGet<VtArray<GfVec2f>>();
            const std::size_t n = vals.size();
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t oldCorner =
                        off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                    std::size_t src = 0;
                    if (n == indices.size()) src = oldCorner;
                    else if (n == numVerts && oldCorner < indices.size())
                        src = (std::size_t)indices[oldCorner];
                    else if (n == faceCounts.size()) src = f;
                    else if (n >= 1) src = 0;
                    if (src < n) {
                        out[(off + (std::size_t)k) * 2 + 0] = (double)vals[src][0];
                        out[(off + (std::size_t)k) * 2 + 1] = (double)vals[src][1];
                    }
                }
                off += (std::size_t)std::max(0, c);
            }
            return true;
        }
        if (comps == 3 && v.IsHolding<VtArray<GfVec3f>>()) {
            const VtArray<GfVec3f>& vals = v.UncheckedGet<VtArray<GfVec3f>>();
            const std::size_t n = vals.size();
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t oldCorner =
                        off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                    std::size_t src = 0;
                    if (n == indices.size()) src = oldCorner;
                    else if (n == numVerts && oldCorner < indices.size())
                        src = (std::size_t)indices[oldCorner];
                    else if (n == faceCounts.size()) src = f;
                    else if (n >= 1) src = 0;
                    if (src < n) {
                        out[(off + (std::size_t)k) * 3 + 0] = (double)vals[src][0];
                        out[(off + (std::size_t)k) * 3 + 1] = (double)vals[src][1];
                        out[(off + (std::size_t)k) * 3 + 2] = (double)vals[src][2];
                    }
                }
                off += (std::size_t)std::max(0, c);
            }
            return true;
        }
        out.clear();
        return false;
    }

    void pushJsonVerts(const std::vector<double>& v, std::vector<float>& out) {
        out.resize(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) out[i] = (float)v[i];
    }

    std::map<std::string, std::shared_ptr<UsdSkelCache>> skelCaches;

    bool skinSetup(const UsdPrim& prim, UsdSkelSkeleton& skel,
                   UsdSkelCache** outCache) {
        UsdPrim p = prim;
        UsdPrim rootPrim;
        while (p) {
            if (p.IsA<UsdSkelRoot>()) { rootPrim = p; break; }
            p = p.GetParent();
        }
        if (!rootPrim) return false;
        // The skeleton binding is usually authored on the SkelRoot; fall back to
        // the mesh's own binding if not.
        {
            UsdSkelBindingAPI rb(rootPrim);
            if (!rb || !rb.GetSkeleton(&skel) || !skel) {
                UsdSkelBindingAPI mb(prim);
                if (!mb || !mb.GetSkeleton(&skel) || !skel) return false;
            }
        }
        const std::string rootPath = rootPrim.GetPath().GetString();
        auto it = skelCaches.find(rootPath);
        if (it == skelCaches.end()) {
            auto c = std::make_shared<UsdSkelCache>();
            c->Populate(UsdSkelRoot(rootPrim), UsdPrimAllPrimsPredicate);
            it = skelCaches.emplace(rootPath, c).first;
        }
        *outCache = it->second.get();
        return true;
    }

    int emitMeshImpl(const UsdPrim& prim, const float* bakeMatrix) {
        UsdGeomMesh mesh(prim);
        VtArray<GfVec3f> points;
        VtArray<int> counts;
        VtArray<int> indices;
        if (!mesh.GetPointsAttr().Get(&points, tc) ||
            !mesh.GetFaceVertexCountsAttr().Get(&counts, tc) ||
            !mesh.GetFaceVertexIndicesAttr().Get(&indices, tc)) {
            return -1;
        }
        if (points.empty() || counts.empty() || indices.empty()) return -1;
        const std::size_t numVerts = points.size();
        const std::size_t cornerTotal = indices.size();
        const std::vector<int> origIdx(indices.begin(), indices.end());

        bool leftHanded = false;
        TfToken orientation;
        if (mesh.GetOrientationAttr().Get(&orientation, tc)) {
            leftHanded = (orientation == UsdGeomTokens->leftHanded);
        }

        UsdSkelSkeleton skel;
        UsdSkelCache* scache = nullptr;
        bool skinned = skinSetup(prim, skel, &scache);
        UsdSkelSkinningQuery skinQuery;
        UsdSkelSkeletonQuery skelQuery;
        if (skinned) {
            skinQuery = scache->GetSkinningQuery(prim);
            skelQuery = scache->GetSkelQuery(skel);
            if (!skinQuery.HasJointInfluences()) skinned = false;
        }

        // Subdivide -> skin: obtain the joint skinning matrices in binding order
        // (indices from ComputeVaryingJointInfluences) + geomBind + the
        // mesh-local conversion for a given time.
        auto skinMatricesAt = [&](UsdTimeCode t, std::vector<GfMatrix4d>& xord,
                                  GfMatrix4d& G, GfMatrix4d& conv) -> bool {
            VtArray<GfMatrix4d> xf;
            if (!skelQuery.ComputeSkinningTransforms(&xf, t) || xf.empty()) return false;
            xord.assign(xf.begin(), xf.end());
            VtTokenArray bindOrder;
            if (skinQuery.GetJointOrder(&bindOrder) &&
                bindOrder.size() == xf.size()) {
                VtTokenArray skelJ;
                skel.GetJointsAttr().Get(&skelJ);
                if (skelJ.size() == xf.size()) {
                    std::unordered_map<std::string, int> mp;
                    for (std::size_t i = 0; i < skelJ.size(); ++i)
                        mp[skelJ[i].GetString()] = (int)i;
                    for (std::size_t b = 0; b < bindOrder.size(); ++b) {
                        std::unordered_map<std::string, int>::const_iterator it =
                            mp.find(bindOrder[b].GetString());
                        if (it != mp.end()) xord[b] = xf[it->second];
                    }
                }
            }
            G = skinQuery.GetGeomBindTransform(t);
            UsdGeomXformCache xc(t);
            const GfMatrix4d mw = xc.GetLocalToWorldTransform(prim);
            const GfMatrix4d sw = xc.GetLocalToWorldTransform(skel.GetPrim());
            // Skinned points come out of UsdSkel in SKELETON space (skel prim
            // local). To store them in the MESH's local frame (so the entry's
            // own world matrix places them correctly) we need, for USD's
            // row-vector convention (p' = p * M):
            //   q = p_skel * skelWorld * inv(meshWorld)
            // i.e. conv = skelWorld * inv(meshWorld). The old order
            // inv(meshWorld) * skelWorld only cancels when the mesh and skel
            // share a world; parts whose prim carries its own bind offset
            // (shoes/geomBind) drifted along that offset axis (sideways).
            conv = sw * mw.GetInverse();
            return true;
        };

        std::vector<GfMatrix4d> xordTc;
        GfMatrix4d gTc, convTc;
        std::vector<int> skinIdx4;
        std::vector<float> skinWt4;
        bool refinedSkin = false;

        SubdivMesh cage;
        cage.verts.resize(numVerts * 3);
        for (std::size_t i = 0; i < numVerts; ++i) {
            cage.verts[i * 3 + 0] = (double)points[i][0];
            cage.verts[i * 3 + 1] = (double)points[i][1];
            cage.verts[i * 3 + 2] = (double)points[i][2];
        }
        cage.fsize.assign(counts.begin(), counts.end());
        cage.cv.assign(indices.begin(), indices.end());
        if (leftHanded) {
            std::size_t off = 0;
            for (std::size_t f = 0; f < cage.fsize.size(); ++f) {
                const int c = cage.fsize[f];
                if (c > 1 && off + (std::size_t)c <= cage.cv.size()) {
                    std::reverse(cage.cv.begin() + (std::ptrdiff_t)off,
                                 cage.cv.begin() + (std::ptrdiff_t)(off + (std::size_t)c));
                }
                off += (std::size_t)std::max(0, c);
            }
        }

        emplaceCornerPrimvar(prim, "st", 2, leftHanded, numVerts, cage.fsize,
                             origIdx, cage.cuv, 0.0);
        emplaceCornerPrimvar(prim, "displayColor", 3, leftHanded, numVerts,
                             cage.fsize, origIdx, cage.ccol, 1.0);

        bool canSubdiv = cornerTotal == cage.cv.size() && numVerts > 0;
        if (canSubdiv) {
            for (std::size_t f = 0; f < cage.fsize.size(); ++f) {
                if (cage.fsize[f] < 3) { canSubdiv = false; break; }
            }
        }
        if (canSubdiv) {
            for (std::size_t i = 0; i < cage.cv.size(); ++i) {
                if (cage.cv[i] < 0 || (std::size_t)cage.cv[i] >= numVerts) {
                    canSubdiv = false;
                    break;
                }
            }
        }
        int level = canSubdiv ? subdivLevel(mesh) : 0;
        std::unordered_set<std::uint64_t> sharp;
        if (level > 0) buildSharpKeys(mesh, (int)numVerts, sharp);

        // Correct UsdSkel + subdivision order: refine the UNSKINNED cage
        // (positions + dense skin weights) and skin the REFINED vertices with
        // subdivided weights. Skinning the cage then subdividing instead makes
        // each part's limit surface drift and z-fight.
        SubdivMesh sm;
        if (skinned && bakeMatrix == nullptr &&
            skinMatricesAt(tc, xordTc, gTc, convTc)) {
            const int J = (int)xordTc.size();
            VtIntArray infJ;
            VtFloatArray infW;
            int numInf = 0;
            bool haveInf = false;
            if (J > 0 && numVerts > 0 &&
                skinQuery.ComputeVaryingJointInfluences(numVerts, &infJ, &infW, tc) &&
                infJ.size() == infW.size()) {
                numInf = (int)(infJ.size() / numVerts);
                haveInf = (numInf > 0);
            }
            if (haveInf) {
                std::vector<double> W0((std::size_t)numVerts * (std::size_t)J, 0.0);
                for (std::size_t v = 0; v < numVerts; ++v) {
                    for (int k = 0; k < numInf; ++k) {
                        const std::size_t src = v * (std::size_t)numInf + (std::size_t)k;
                        const int j = infJ[src];
                        const double w = infW[src];
                        if (j >= 0 && j < J && w > 0.0)
                            W0[v * (std::size_t)J + (std::size_t)j] += w;
                    }
                }
                SubdivMesh rest = cage;
                rest.wdim = J;
                rest.w.swap(W0);
                for (int lv = 0; lv < level; ++lv)
                    subdivOnce(rest, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
                const int nRest = (int)(rest.verts.size() / 3);
                if (nRest > 0 &&
                    rest.w.size() == (std::size_t)nRest * (std::size_t)J) {
                    denseTop4(rest.w, nRest, J, skinIdx4, skinWt4);
                    skinRefinedVerts(rest.verts, nRest, skinIdx4, skinWt4,
                                     xordTc, gTc, convTc);
                    refinedSkin = true;
                    sm = std::move(rest);
                }
            }
        }
        if (!refinedSkin) {
            sm = cage;
            for (int lv = 0; lv < level; ++lv) {
                subdivOnce(sm, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
            }
        }
        const int skinIdx = -1;  // UsdSkel is baked into the per-frame points
        if (bakeMatrix) {
            std::vector<double> b(sm.verts.size());
            for (std::size_t v = 0; v + 2 < sm.verts.size(); v += 3) {
                const double x = sm.verts[v], y = sm.verts[v + 1], z = sm.verts[v + 2];
                b[v]     = bakeMatrix[0] * x + bakeMatrix[4] * y + bakeMatrix[8]  * z + bakeMatrix[12];
                b[v + 1] = bakeMatrix[1] * x + bakeMatrix[5] * y + bakeMatrix[9]  * z + bakeMatrix[13];
                b[v + 2] = bakeMatrix[2] * x + bakeMatrix[6] * y + bakeMatrix[10] * z + bakeMatrix[14];
            }
            sm.verts.swap(b);
        }

        json md;
        md["material"] = materialFor(prim);
        md["skin"] = skinIdx;
        md["numVertices"] = (int)(sm.verts.size() / 3);
        md["numFaces"] = (int)sm.fsize.size();
        std::vector<float> vf;
        pushJsonVerts(sm.verts, vf);
        md["vertices"] = buffers.addF32(vf.data(), vf.size());
        md["faceIndices"] = buffers.addI32(sm.cv.data(), sm.cv.size());
        md["faceCounts"] = buffers.addI32(sm.fsize.data(), sm.fsize.size());
        md["hasUVs"] = false;
        md["texCoordComponents"] = 0;
        md["hasVertexColors"] = false;
        md["vertexColorsAreMaterial"] = false;

        if (!sm.cuv.empty()) {
            std::vector<float> uvf;
            pushJsonVerts(sm.cuv, uvf);
            md["uvs"] = buffers.addF32(uvf.data(), uvf.size());
            md["hasUVs"] = true;
            md["texCoordComponents"] = 2;
        }
        if (!sm.ccol.empty()) {
            std::vector<float> cf;
            pushJsonVerts(sm.ccol, cf);
            md["vertexColors"] = buffers.addF32(cf.data(), cf.size());
            md["hasVertexColors"] = true;
        }

        if (bakeMatrix == nullptr) {
            std::vector<double> ts;
            if (refinedSkin && stage->HasAuthoredTimeCodeRange() &&
                stage->GetEndTimeCode() > stage->GetStartTimeCode()) {
                for (double t = stage->GetStartTimeCode();
                     t <= stage->GetEndTimeCode() + 0.5; t += 1.0) {
                    ts.push_back(t);
                }
            } else {
                mesh.GetPointsAttr().GetTimeSamples(&ts);
            }
            if (ts.size() >= 2) {
                const int outVerts = (int)(sm.verts.size() / 3);
                std::vector<double> times;
                std::vector<float> flat;
                bool ok = outVerts > 0;
                const double tps_ = (tps > 1e-9) ? tps : 24.0;
                for (double t : ts) {
                    VtArray<GfVec3f> pv;
                    if (!mesh.GetPointsAttr().Get(&pv, UsdTimeCode(t)) ||
                        pv.size() != numVerts) { ok = false; break; }
                    SubdivMesh fm;
                    fm.fsize = cage.fsize;
                    fm.cv = cage.cv;
                    fm.verts.resize(numVerts * 3);
                    for (std::size_t i = 0; i < numVerts; ++i) {
                        fm.verts[i * 3 + 0] = (double)pv[i][0];
                        fm.verts[i * 3 + 1] = (double)pv[i][1];
                        fm.verts[i * 3 + 2] = (double)pv[i][2];
                    }
                    for (int lv = 0; lv < level; ++lv) {
                        subdivOnce(fm, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
                    }
                    if ((int)(fm.verts.size() / 3) != outVerts) { ok = false; break; }
                    if (refinedSkin) {
                        std::vector<GfMatrix4d> xo;
                        GfMatrix4d g, cv;
                        if (!skinMatricesAt(UsdTimeCode(t), xo, g, cv)) {
                            ok = false;
                            break;
                        }
                        skinRefinedVerts(fm.verts, outVerts, skinIdx4, skinWt4,
                                         xo, g, cv);
                    }
                    for (std::size_t i = 0; i < fm.verts.size(); ++i)
                        flat.push_back((float)fm.verts[i]);
                    times.push_back(t / tps_);
                    allAnimTimes.push_back(t / tps_);
                }
                if (ok && !times.empty()) {
                    json a;
                    a["times"] = json::array();
                    for (double t : times) a["times"].push_back(t);
                    a["points"] = buffers.addF32(flat.data(), flat.size());
                    md["anim"] = a;
                }
            }
        }

        const int idx = (int)meshes.size();
        meshes.push_back(md);
        return idx;
    }

    int emitMesh(const UsdPrim& prim) { return emitMeshImpl(prim, nullptr); }

    void worldColMajor(const UsdPrim& prim, float out[16]) {
        matIdentity(out);
        UsdGeomImageable img(prim);
        if (img) {
            GfMatrix4d m = img.ComputeLocalToWorldTransform(tc);
            float local[16];
            matColMajor(m, local);
            float root[16];
            rootMatrix(upAxis, metersPerUnit, root);
            matMul(root, local, out);
        } else {
            rootMatrix(upAxis, metersPerUnit, out);
        }
    }

    template <typename T>
    bool attrValue(const UsdPrim& prim, const char* name, T& out) {
        UsdAttribute a = prim.GetAttribute(TfToken(name));
        if (!a || !a.IsAuthored()) return false;
        return a.Get(&out, tc);
    }

    bool attrNum(const UsdPrim& prim, const char* name, double& out) {
        UsdAttribute a = prim.GetAttribute(TfToken(name));
        if (!a || !a.IsAuthored()) return false;
        VtValue v;
        if (!a.Get(&v, tc)) return false;
        return numFromValue(v, out);
    }

    void collectCamera(const UsdPrim& prim) {
        json c;
        c["path"] = prim.GetPath().GetString();
        c["name"] = prim.GetName().GetString();
        float world[16];
        worldColMajor(prim, world);
        c["world"] = json::array();
        for (int i = 0; i < 16; ++i) c["world"].push_back(world[i]);
        c["focalLength"] = 50.0;
        c["hAperture"] = 20.955;
        c["vAperture"] = 15.2908;
        c["nearClip"] = 0.1;
        c["farClip"] = 1000000.0;
        c["orthographic"] = false;
        c["shiftX"] = 0.0;
        c["shiftY"] = 0.0;
        c["sensorFit"] = 1;

        double focal = 0.0, ha = 0.0, va = 0.0;
        const bool af = attrNum(prim, "focalLength", focal) && focal > 1e-9;
        const bool ah = attrNum(prim, "horizontalAperture", ha) && ha > 1e-9;
        const bool av = attrNum(prim, "verticalAperture", va) && va > 1e-9;
        if (af && focal < 1.0 && ah && ha > 1e-6) {
            const double ratioF = focal / ha;
            const double ratioV = av ? (va / ha) : 0.5625;
            const double stdH = 24.576;
            c["hAperture"] = stdH;
            c["vAperture"] = stdH * ratioV;
            c["focalLength"] = stdH * ratioF;
        } else if (af && focal < 1.0) {
            c["focalLength"] = 50.0;
            c["hAperture"] = 24.576;
            c["vAperture"] = 24.576 * 0.5625;
        } else {
            if (af) c["focalLength"] = focal;
            if (ah) c["hAperture"] = ha;
            if (av) c["vAperture"] = va;
        }

        double offx = 0.0, offy = 0.0;
        if (ah && ha > 1e-9 && attrNum(prim, "horizontalApertureOffset", offx)) {
            c["shiftX"] = offx / ha;
        }
        if (av && va > 1e-9 && attrNum(prim, "verticalApertureOffset", offy)) {
            c["shiftY"] = offy / va;
        }

        GfVec2f clip;
        if (attrValue(prim, "clippingRange", clip)) {
            const double mpu = metersPerUnit > 1e-9 ? metersPerUnit : 1.0;
            if (clip[0] > 0.0f) c["nearClip"] = clip[0] * mpu;
            if (clip[1] > clip[0]) c["farClip"] = clip[1] * mpu;
        }
        TfToken projection;
        if (attrValue(prim, "projection", projection)) {
            c["orthographic"] = (projection == UsdGeomTokens->orthographic);
        }
        cameras.push_back(c);
    }

    void collectLight(const UsdPrim& prim) {
        const std::string type = prim.GetTypeName().GetString();
        json l;
        l["path"] = prim.GetPath().GetString();
        l["name"] = prim.GetName().GetString();
        l["type"] = type;
        float world[16];
        worldColMajor(prim, world);
        l["world"] = json::array();
        for (int i = 0; i < 16; ++i) l["world"].push_back(world[i]);
        l["kind"] = 0;
        l["color"] = json::array({1.0, 1.0, 1.0});
        l["intensity"] = 1.0;
        l["exposure"] = 0.0;
        l["radius"] = 0.5;
        l["width"] = 1.0;
        l["height"] = 1.0;
        l["length"] = 1.0;
        l["angle"] = 45.0;

        GfVec3f color;
        if (attrValue(prim, "inputs:color", color)) {
            l["color"] = json::array({color[0], color[1], color[2]});
        }
        double d = 0.0;
        if (attrNum(prim, "inputs:intensity", d)) l["intensity"] = d;
        if (attrNum(prim, "inputs:exposure", d)) l["exposure"] = d;

        if (type == "RectLight") {
            l["kind"] = 3;
            if (attrNum(prim, "inputs:width", d) && d > 1e-6) l["width"] = d;
            if (attrNum(prim, "inputs:height", d) && d > 1e-6) l["height"] = d;
        } else if (type == "DistantLight") {
            l["kind"] = 1;
            if (attrNum(prim, "inputs:angle", d) && d > 0.0) l["angle"] = d * 2.0;
            else l["angle"] = 0.53 * 2.0;
        } else if (type == "DomeLight") {
            l["kind"] = 4;
            SdfAssetPath tex;
            if (attrValue(prim, "inputs:texture:file", tex)) {
                std::string p = tex.GetResolvedPath();
                if (p.empty()) p = tex.GetAssetPath();
                p = resolveAsset(p, baseDir);
                std::error_code ec;
                if (!p.empty() && std::filesystem::is_regular_file(std::filesystem::path(p), ec)) {
                    l["textureFile"] = p;
                }
            }
        } else if (type == "DiskLight") {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
        } else if (type == "CylinderLight") {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
            if (attrNum(prim, "inputs:length", d) && d > 1e-6) l["length"] = d;
        } else {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
        }
        lights.push_back(l);
    }

    void collectSceneObjects(const UsdPrim& prim) {
        const std::string type = prim.GetTypeName().GetString();
        const bool isCamera = (type == "Camera");
        const bool isLight = !type.empty() && type.size() >= 5 &&
                             type.compare(type.size() - 5, 5, "Light") == 0;
        if (isCamera || isLight) {
            json o;
            o["path"] = prim.GetPath().GetString();
            o["name"] = prim.GetName().GetString();
            o["type"] = type;
            sceneObjects.push_back(o);
            if (isCamera) collectCamera(prim);
            else collectLight(prim);
        }
        for (const UsdPrim& c : prim.GetChildren()) collectSceneObjects(c);
    }

    bool skipGuideSubtree(const UsdPrim& prim) {
        if (keepGuides) return false;
        const std::string name = lowerStr(prim.GetName().GetString());
        if (name.rfind("wgt", 0) == 0) return true;
        if (name.find("fog") != std::string::npos) return true;
        return false;
    }

    double curveRadiusCap(const std::vector<GfVec3d>& poly) {
        if (poly.size() < 2) return 0.0;
        std::vector<double> segs;
        segs.reserve(poly.size() - 1);
        for (std::size_t i = 0; i + 1 < poly.size(); ++i)
            segs.push_back((poly[i + 1] - poly[i]).GetLength());
        std::sort(segs.begin(), segs.end());
        const std::size_t n = segs.size();
        const double med = (n & 1) ? segs[n / 2]
                                   : 0.5 * (segs[n / 2 - 1] + segs[n / 2]);
        return 0.5 * med;
    }

    int tessellateCurves(const UsdPrim& prim, double widthsScale) {
        UsdGeomCurves curve(prim);
        VtArray<GfVec3f> pts;
        VtArray<int> counts;
        if (!curve.GetPointsAttr().Get(&pts, tc) ||
            !curve.GetCurveVertexCountsAttr().Get(&counts, tc)) {
            return -1;
        }
        if (pts.empty() || counts.empty()) return -1;
        VtArray<float> widths;
        bool haveW = false;
        {
            VtValue wv;
            if (curve.GetWidthsAttr().Get(&wv, tc) &&
                wv.IsHolding<VtArray<float>>()) {
                widths = wv.UncheckedGet<VtArray<float>>();
                haveW = true;
            }
        }
        if (widthsScale <= 0) widthsScale = 1.0;
        std::vector<GfVec3d> P(pts.size());
        for (std::size_t i = 0; i < pts.size(); ++i) P[i] = GfVec3d(pts[i]);
        std::vector<int> cnt(counts.begin(), counts.end());
        const bool perCurveWidth = haveW && (int)widths.size() == (int)cnt.size();
        auto cross = [](const GfVec3d& u, const GfVec3d& v) {
            return GfVec3d(u[1] * v[2] - u[2] * v[1],
                           u[2] * v[0] - u[0] * v[2],
                           u[0] * v[1] - u[1] * v[0]);
        };
        auto radiusFor = [&](int ci, int gp) -> double {
            if (haveW && !widths.empty()) {
                const int wi = perCurveWidth
                    ? std::min(ci, (int)widths.size() - 1)
                    : std::min(gp, (int)widths.size() - 1);
                const double w = (double)widths[wi];
                if (w > 0) return w * 0.5 * widthsScale;
            }
            return 0.01 * widthsScale;
        };
        const double PI = 3.14159265358979323846;
        std::vector<double> verts;
        std::vector<int> fi, fc;
        int cursor = 0;
        const int sides = 4;
        for (int ci = 0; ci < (int)cnt.size(); ++ci) {
            const int c = cnt[ci];
            if (c < 2 || cursor + c > (int)P.size()) {
                cursor += std::max(c, 0);
                continue;
            }
            const int pointBase = cursor;
            std::vector<GfVec3d> poly(P.begin() + cursor, P.begin() + cursor + c);
            cursor += c;
            const double rcap = curveRadiusCap(poly);
            std::vector<std::vector<GfVec3d>> rings;
            rings.reserve(poly.size());
            for (int pi = 0; pi < c; ++pi) {
                const GfVec3d pt = poly[pi];
                GfVec3d d = (pi + 1 < c) ? (poly[pi + 1] - pt)
                                         : (pt - poly[pi - 1]);
                double ln = d.GetLength();
                if (ln <= 0) ln = 1;
                d /= ln;
                const GfVec3d up = (std::abs(d[1]) < 0.9) ? GfVec3d(0, 1, 0)
                                                          : GfVec3d(1, 0, 0);
                GfVec3d a = cross(d, up);
                double al = a.GetLength();
                if (al <= 0) al = 1;
                a /= al;
                const GfVec3d b = cross(d, a);
                double r = radiusFor(ci, pointBase + pi);
                if (rcap > 0) r = std::min(r, rcap);
                std::vector<GfVec3d> ring;
                ring.reserve(sides);
                for (int s = 0; s < sides; ++s) {
                    const double ang = 2.0 * PI * s / sides;
                    ring.push_back(pt + (a * std::cos(ang) + b * std::sin(ang)) * r);
                }
                rings.push_back(std::move(ring));
            }
            const int base = (int)verts.size() / 3;
            for (const auto& ring : rings) {
                for (const auto& v : ring) {
                    verts.push_back(v[0]);
                    verts.push_back(v[1]);
                    verts.push_back(v[2]);
                }
            }
            for (int ri = 0; ri + 1 < (int)rings.size(); ++ri) {
                for (int s = 0; s < sides; ++s) {
                    const int s2 = (s + 1) % sides;
                    const int a0 = base + ri * sides + s;
                    const int a1 = base + ri * sides + s2;
                    const int b0 = base + (ri + 1) * sides + s;
                    const int b1 = base + (ri + 1) * sides + s2;
                    fi.push_back(a0); fi.push_back(a1);
                    fi.push_back(b1); fi.push_back(b0);
                    fc.push_back(4);
                }
            }
        }
        if (fc.empty()) return -1;
        json md;
        md["material"] = materialFor(prim);
        md["skin"] = -1;
        md["numVertices"] = (int)verts.size() / 3;
        md["numFaces"] = (int)fc.size();
        std::vector<float> vf(verts.size());
        for (std::size_t i = 0; i < verts.size(); ++i) vf[i] = (float)verts[i];
        md["vertices"] = buffers.addF32(vf.data(), vf.size());
        md["faceIndices"] = buffers.addI32(fi.data(), fi.size());
        md["faceCounts"] = buffers.addI32(fc.data(), fc.size());
        md["hasUVs"] = false;
        md["texCoordComponents"] = 0;
        md["hasVertexColors"] = false;
        md["vertexColorsAreMaterial"] = false;
        const int idx = (int)meshes.size();
        meshes.push_back(md);
        return idx;
    }

    bool curveDuplicate(const UsdPrim& prim) {
        UsdGeomCurves curve(prim);
        VtArray<GfVec3f> pts;
        VtArray<int> counts;
        if (!curve.GetPointsAttr().Get(&pts, tc) || pts.empty()) return false;
        UsdGeomXformCache xc(tc);
        GfMatrix4d wm = xc.GetLocalToWorldTransform(prim);
        std::string sig = prim.GetTypeName().GetString();
        sig += "|";
        for (int c : counts) { sig += std::to_string(c); sig += ","; }
        sig += "|";
        char buf[64];
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const GfVec3d wp = wm.Transform(GfVec3d(pts[i]));
            for (int k = 0; k < 3; ++k) {
                std::snprintf(buf, sizeof(buf), "%.3f,", wp[k]);
                sig += buf;
            }
        }
        const std::size_t h = std::hash<std::string>{}(sig);
        if (curveSigs.count(h)) return true;
        curveSigs.insert(h);
        return false;
    }

    std::vector<std::tuple<int, std::string, std::string>>
    collectPrototypeMeshes(const UsdPrim& protoPrim) {
        std::vector<std::tuple<int, std::string, std::string>> out;
        float ident[16];
        matIdentity(ident);
        std::function<void(const UsdPrim&, const float*)> rec =
            [&](const UsdPrim& prim, const float* acc) {
                float m[16];
                matIdentity(m);
                UsdGeomXformable x(prim);
                if (x) {
                    GfMatrix4d lm;
                    bool r = false;
                    if (x.GetLocalTransformation(&lm, &r, tc)) matColMajor(lm, m);
                }
                float combined[16];
                for (int col = 0; col < 4; ++col) {
                    for (int row = 0; row < 4; ++row) {
                        float s = 0;
                        for (int k = 0; k < 4; ++k) s += acc[k * 4 + row] * m[col * 4 + k];
                        combined[col * 4 + row] = s;
                    }
                }
                if (prim.IsA<UsdGeomMesh>()) {
                    const int mi = emitMeshImpl(prim, combined);
                    if (mi >= 0) out.push_back(std::make_tuple(
                        mi, prim.GetPath().GetString(), prim.GetName().GetString()));
                }
                for (const UsdPrim& c : prim.GetChildren()) rec(c, combined);
            };
        rec(protoPrim, ident);
        return out;
    }

    int emitPointInstancer(const UsdPrim& prim, int parent) {
        UsdGeomPointInstancer pi(prim);
        SdfPathVector targets;
        if (!pi.GetPrototypesRel().GetTargets(&targets) || targets.empty()) return -1;
        struct Proto {
            std::string path, name;
            std::vector<std::tuple<int, std::string, std::string>> meshes;
        };
        std::vector<Proto> protos;
        for (const SdfPath& t : targets) {
            UsdPrim pp = stage->GetPrimAtPath(t);
            if (!pp) continue;
            protos.push_back({pp.GetPath().GetString(), pp.GetName().GetString(),
                              collectPrototypeMeshes(pp)});
            protoRoots.insert(pp.GetPath().GetString());
        }
        if (protos.empty()) return -1;
        const int ni = addNode(prim, parent, false, -1, true, (int)instancers.size());
        VtArray<GfMatrix4d> xforms;
        const bool okx = pi.ComputeInstanceTransformsAtTime(
            &xforms, tc, tc, UsdGeomPointInstancer::ExcludeProtoXform);
        VtArray<int> protoIndices;
        pi.GetProtoIndicesAttr().Get(&protoIndices, tc);
        std::vector<std::vector<float>> groups(protos.size());
        if (okx) {
            for (std::size_t i = 0; i < xforms.size(); ++i) {
                if ((int)i >= (int)protoIndices.size()) break;
                const int pidx = protoIndices[i];
                if (pidx >= 0 && pidx < (int)groups.size()) {
                    float c[16];
                    matColMajor(xforms[i], c);
                    for (int k = 0; k < 16; ++k) groups[pidx].push_back(c[k]);
                }
            }
        }
        json protoRecords = json::array();
        for (std::size_t gi = 0; gi < protos.size(); ++gi) {
            json e;
            e["path"] = protos[gi].path;
            e["name"] = protos[gi].name;
            e["instanceCount"] = (int)(groups[gi].size() / 16);
            e["meshIndices"] = json::array();
            e["meshPaths"] = json::array();
            e["meshNames"] = json::array();
            for (const auto& mm : protos[gi].meshes) {
                e["meshIndices"].push_back(std::get<0>(mm));
                e["meshPaths"].push_back(std::get<1>(mm));
                e["meshNames"].push_back(std::get<2>(mm));
            }
            if (!groups[gi].empty())
                e["transforms"] = buffers.addF32(groups[gi].data(), groups[gi].size());
            protoRecords.push_back(e);
        }
        json inst;
        inst["name"] = prim.GetName().GetString();
        inst["path"] = prim.GetPath().GetString();
        inst["prototypes"] = protoRecords;
        instancers.push_back(inst);
        return ni;
    }

    void walk(const UsdPrim& prim, int parent) {
        if (protoRoots.count(prim.GetPath().GetString())) return;
        if (skipGuideSubtree(prim)) return;
        if (!subtreeHasGeo(prim)) return;
        if (prim.IsA<UsdGeomPointInstancer>()) {
            emitPointInstancer(prim, parent);
            return;
        }
        if (prim.IsA<UsdGeomMesh>()) {
            const int mi = emitMeshImpl(prim, nullptr);
            if (mi < 0) return;
            const int ni = addNode(prim, parent, true, mi);
            for (const UsdPrim& c : prim.GetChildren()) walk(c, ni);
            return;
        }
        if (prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            if (curveDuplicate(prim)) return;
            const int mi = tessellateCurves(prim, 1.0);
            if (mi < 0) return;
            const int ni = addNode(prim, parent, true, mi);
            for (const UsdPrim& c : prim.GetChildren()) walk(c, ni);
            return;
        }
        const int ni = addNode(prim, parent, false, -1);
        for (const UsdPrim& c : prim.GetChildren()) walk(c, ni);
    }
};

bool hasMeshDescendant(const UsdPrim& prim) {
    if (prim.IsA<UsdGeomMesh>()) return true;
    for (const UsdPrim& c : prim.GetChildren()) {
        if (hasMeshDescendant(c)) return true;
    }
    return false;
}

bool unsupportedFeature(const UsdStageRefPtr& stage, std::string& why) {
    for (const UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<UsdGeomPointInstancer>()) { why = "PointInstancer"; return true; }
        if (prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            why = "curves"; return true;
        }
        if (prim.HasRelationship(TfToken("skel:skeleton"))) { why = "skinning"; return true; }
        const bool geoBranch = prim.IsA<UsdGeomMesh>() || hasMeshDescendant(prim);
        if (geoBranch && prim.IsA<UsdGeomXformable>()) {
            bool resets = false;
            UsdGeomXformable x(prim);
            for (const UsdGeomXformOp& op : x.GetOrderedXformOps(&resets)) {
                std::vector<double> samples;
                op.GetAttr().GetTimeSamples(&samples);
                if (samples.size() > 1) {
                    why = "xform-animation:" + prim.GetPath().GetString();
                    return true;
                }
            }
        }
        if (prim.IsA<UsdGeomMesh>()) {
            UsdGeomMesh mesh(prim);
            UsdAttribute attrs[3] = {
                mesh.GetPointsAttr(),
                mesh.GetFaceVertexCountsAttr(),
                mesh.GetFaceVertexIndicesAttr()
            };
            for (const UsdAttribute& a : attrs) {
                std::vector<double> samples;
                a.GetTimeSamples(&samples);
                if (samples.size() > 1) {
                    why = "mesh-animation:" + prim.GetPath().GetString();
                    return true;
                }
            }
        }
    }
    return false;
}

void writeReport(const std::string& path, const json& stats) {
    if (path.empty()) return;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (f) f << stats.dump(2) << "\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string input;
    std::string output;
    std::string reportPath;
    double timeCode = 0.0;
    bool haveTime = false;
    bool showVersion = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& dst) {
            if (i + 1 < argc) { dst = argv[++i]; return true; }
            return false;
        };
        if (a == "--input") { if (!next(input)) return 2; }
        else if (a == "--out") { if (!next(output)) return 2; }
        else if (a == "--report") { if (!next(reportPath)) return 2; }
        else if (a == "--time") {
            std::string v;
            if (!next(v)) return 2;
            timeCode = std::stod(v);
            haveTime = true;
        } else if (a == "--version") {
            showVersion = true;
        } else if (a == "--help" || a == "-h") {
            std::cout << "usdhelper_native --input <usd> --out <usdarc> [--time <tc>] [--report <json>]\n";
            return 0;
        }
    }

    if (showVersion) {
        std::cout << "usdhelper_native 0.4.0  usd 26.11\n";
        return 0;
    }
    if (input.empty() || output.empty()) {
        std::cerr << "usdhelper_native: --input and --out are required\n";
        return 2;
    }

#ifdef _WIN32
    {
        char exePath[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exePath, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::string exeDir(exePath, n);
            const std::size_t slash = exeDir.find_last_of("\\/");
            if (slash != std::string::npos) exeDir.resize(slash);
            const std::string pyDir = exeDir + "/python";
            const std::string pxrDir = pyDir + "/Lib/site-packages/pxr";
            const char* oldPath = std::getenv("PATH");
            const std::string path = pxrDir + ";" + pyDir + ";" + (oldPath ? oldPath : "");
            _putenv_s("PATH", path.c_str());
            _putenv_s("PXR_PLUGINPATH_NAME", (pxrDir + "/pluginfo").c_str());
        }
    }
#endif
    const auto t0 = std::chrono::steady_clock::now();
    UsdStageRefPtr stage = UsdStage::Open(input);
    if (!stage) {
        std::cerr << "usdhelper_native: could not open " << input << "\n";
        return 1;
    }

    // Deinstance `instanceable` references so their geometry is reachable.
    {
        std::vector<UsdPrim> inst;
        for (const UsdPrim& p : stage->Traverse()) {
            if (p.IsInstanceable()) inst.push_back(p);
        }
        for (const UsdPrim& p : inst) p.SetInstanceable(false);
    }
    configureTextureSearch(input);

    Emitter em;
    em.stage = stage;
    em.baseDir = std::filesystem::absolute(std::filesystem::path(input)).parent_path().string();
    em.upAxis = UsdGeomGetStageUpAxis(stage).GetString();
    em.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
    em.tps = stage->GetTimeCodesPerSecond();
    if (em.tps <= 1e-9) em.tps = 24.0;
    {
        const char* kg = std::getenv("NATRON_USD_KEEP_GUIDES");
        em.keepGuides = (kg && *kg) && !envFalse("NATRON_USD_KEEP_GUIDES");
    }

    if (haveTime) {
        em.tc = UsdTimeCode(timeCode);
    } else if (stage->HasAuthoredTimeCodeRange()) {
        em.tc = UsdTimeCode(stage->GetStartTimeCode());
    } else {
        em.tc = UsdTimeCode::Default();
    }

    {
        const int maxCage = envInt("NATRON_USD_SUBDIV_MAX_CAGE", 2000000);
        if (maxCage > 0) {
            std::size_t cage = 0;
            for (const UsdPrim& p : stage->Traverse()) {
                if (!p.IsA<UsdGeomMesh>()) continue;
                UsdGeomMesh m(p);
                TfToken scheme;
                if (!m.GetSubdivisionSchemeAttr().Get(&scheme) ||
                    (scheme != UsdGeomTokens->catmullClark &&
                     scheme != UsdGeomTokens->loop)) {
                    continue;
                }
                VtArray<int> fc;
                if (m.GetFaceVertexCountsAttr().Get(&fc)) cage += fc.size();
            }
            if (cage > (std::size_t)maxCage) em.subdivEnabled = false;
        }
    }

    // Pre-collect PointInstancer prototype roots so the main walk skips them.
    {
        for (const UsdPrim& p : stage->Traverse()) {
            if (!p.IsA<UsdGeomPointInstancer>()) continue;
            SdfPathVector tg;
            if (UsdGeomPointInstancer(p).GetPrototypesRel().GetTargets(&tg)) {
                for (const SdfPath& t : tg) {
                    UsdPrim pp = stage->GetPrimAtPath(t);
                    if (pp) em.protoRoots.insert(pp.GetPath().GetString());
                }
            }
        }
    }

    try {
        em.collectSceneObjects(stage->GetPseudoRoot());
        for (const UsdPrim& root : stage->GetPseudoRoot().GetChildren()) em.walk(root, -1);
    } catch (const std::exception& e) {
        std::cerr << "usdhelper_native: " << e.what() << "\n";
        return 4;
    }

    if (em.nodes.empty()) {
        std::cerr << "usdhelper_native: no nodes\n";
        return 4;
    }

    double animBegin = 0.0;
    double animEnd = 0.0;
    if (!em.allAnimTimes.empty()) {
        double mn = em.allAnimTimes[0];
        double mx = mn;
        for (double t : em.allAnimTimes) {
            mn = std::min(mn, t);
            mx = std::max(mx, t);
        }
        if (stage->HasAuthoredTimeCodeRange()) {
            const double s = stage->GetStartTimeCode() / em.tps;
            const double e = stage->GetEndTimeCode() / em.tps;
            if (e > s) { mn = s; mx = e; }
        }
        if (mx > mn) { animBegin = mn; animEnd = mx; }
    }

    json manifest;
    manifest["format"] = "natron-geoarchive";
    manifest["version"] = 1;
    manifest["generator"] = json{{"name", "usdhelper"}, {"version", "0.4.0-native"}, {"usd", "26.11"}};
    manifest["source"] = absolutePath(input);
    manifest["upAxis"] = em.upAxis;
    manifest["metersPerUnit"] = em.metersPerUnit;
    manifest["timeCodeUsed"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    manifest["timeCodesPerSecond"] = em.tps;
    float root[16];
    rootMatrix(em.upAxis, em.metersPerUnit, root);
    manifest["rootMatrix"] = json::array();
    for (int i = 0; i < 16; ++i) manifest["rootMatrix"].push_back(root[i]);
    manifest["animTimeBegin"] = animBegin;
    manifest["animTimeEnd"] = animEnd;
    manifest["reverseWinding"] = false;
    manifest["nodes"] = em.nodes;
    manifest["meshes"] = em.meshes;
    manifest["materials"] = em.materials;
    manifest["instancers"] = em.instancers;
    manifest["sceneObjects"] = em.sceneObjects;
    manifest["cameras"] = em.cameras;
    manifest["lights"] = em.lights;

    const std::string blob = manifest.dump();
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "usdhelper_native: cannot write " << output << "\n";
        return 4;
    }
    const char magic[8] = {'U','S','D','A','R','C','1','\n'};
    out.write(magic, 8);
    const std::uint64_t jsonLen = (std::uint64_t)blob.size();
    out.write(reinterpret_cast<const char*>(&jsonLen), 8);
    out.write(blob.data(), (std::streamsize)blob.size());
    em.buffers.writeTo(out);
    out.close();
    if (!out) {
        std::remove(output.c_str());
        std::cerr << "usdhelper_native: write failed\n";
        return 4;
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(t1 - t0).count();
    json stats;
    stats["nodes"] = em.nodes.size();
    stats["meshes"] = em.meshes.size();
    stats["materials"] = em.materials.size();
    stats["cameras"] = em.cameras.size();
    stats["lights"] = em.lights.size();
    stats["instancers"] = em.instancers.size();
    stats["animTimeBegin"] = animBegin;
    stats["animTimeEnd"] = animEnd;
    stats["buffers"] = em.buffers.size;
    stats["json"] = jsonLen;
    stats["seconds"] = seconds;
    stats["upAxis"] = em.upAxis;
    stats["metersPerUnit"] = em.metersPerUnit;
    stats["timeCode"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    int animatedNodes = 0;
    for (const auto& nd : em.nodes) if (nd.contains("anim")) ++animatedNodes;
    int animatedMeshes = 0;
    for (const auto& me : em.meshes) if (me.contains("anim")) ++animatedMeshes;
    long long instances = 0;
    for (const auto& in : em.instancers) {
        if (!in.contains("prototypes")) continue;
        for (const auto& pr : in["prototypes"]) {
            if (pr.contains("transforms")) instances += pr["transforms"].value("count", 0) / 16;
        }
    }
    stats["animatedNodes"] = animatedNodes;
    stats["animatedMeshes"] = animatedMeshes;
    stats["animRange"] = json::array({animBegin, animEnd});
    stats["instances"] = instances;
    writeReport(reportPath, stats);
    std::cerr << "usdhelper_native: " << input << " -> " << output << "  " << stats.dump() << "\n";
    return 0;
}





