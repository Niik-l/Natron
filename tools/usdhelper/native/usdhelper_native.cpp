#include "pxr/pxr.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usdGeom/mesh.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/basisCurves.h"
#include "pxr/usd/usdGeom/nurbsCurves.h"
#include "pxr/usd/usdGeom/pointInstancer.h"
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

#include "nlohmann/json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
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

std::string resolveAsset(const std::string& p, const std::string& baseDir) {
    if (p.empty()) return std::string();
    std::filesystem::path path(p);
    if (path.is_relative()) path = std::filesystem::path(baseDir) / path;
    std::error_code ec;
    std::filesystem::path n = std::filesystem::weakly_canonical(path, ec);
    if (ec) n = path.lexically_normal();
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

    float localMatrix[16];
    bool localMatrixValid = false;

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

    int addNode(const UsdPrim& prim, int parent, bool isMesh, int meshIndex) {
        loadLocalMatrix(prim);
        json n;
        n["path"] = prim.GetPath().GetString();
        n["name"] = prim.GetName().GetString();
        n["parent"] = parent;
        n["isMesh"] = isMesh;
        n["meshIndex"] = meshIndex;
        n["isInstancer"] = false;
        n["instancerIndex"] = -1;
        n["role"] = "";
        n["hasTrs"] = false;
        n["matrix"] = json::array();
        for (int i = 0; i < 16; ++i) n["matrix"].push_back(localMatrix[i]);
        n["chanTr"] = -1;
        n["chanRot"] = -1;
        n["chanSc"] = -1;
        n["chanWeights"] = -1;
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

    int emitMesh(const UsdPrim& prim) {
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
        const std::size_t cornerTotal = indices.size();
        const std::size_t numVerts = points.size();

        bool leftHanded = false;
        TfToken orientation;
        if (mesh.GetOrientationAttr().Get(&orientation, tc)) {
            leftHanded = (orientation == UsdGeomTokens->leftHanded);
        }

        std::vector<int> outIndices(indices.begin(), indices.end());
        std::vector<int> faceCounts(counts.begin(), counts.end());
        if (leftHanded) {
            std::size_t off = 0;
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                if (c > 1 && off + (std::size_t)c <= outIndices.size()) {
                    std::reverse(outIndices.begin() + (std::ptrdiff_t)off,
                                 outIndices.begin() + (std::ptrdiff_t)(off + (std::size_t)c));
                }
                off += (std::size_t)std::max(0, c);
            }
        }

        json md;
        md["material"] = materialFor(prim);
        md["skin"] = -1;
        md["numVertices"] = numVerts;
        md["numFaces"] = faceCounts.size();
        md["vertices"] = buffers.addF32(reinterpret_cast<const float*>(points.data()),
                                       numVerts * 3);
        md["faceIndices"] = buffers.addI32(outIndices.data(), outIndices.size());
        md["faceCounts"] = buffers.addI32(faceCounts.data(), faceCounts.size());
        md["hasUVs"] = false;
        md["texCoordComponents"] = 0;
        md["hasVertexColors"] = false;
        md["vertexColorsAreMaterial"] = false;

        VtValue uvValue;
        if (getPrimvar(prim, "st", uvValue) && uvValue.IsHolding<VtArray<GfVec2f>>()) {
            const VtArray<GfVec2f>& vals = uvValue.UncheckedGet<VtArray<GfVec2f>>();
            std::vector<float> flat(cornerTotal * 2, 0.0f);
            std::size_t off = 0;
            const std::size_t n = vals.size();
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t oldCorner = off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                    std::size_t src = 0;
                    if (n == cornerTotal) src = oldCorner;
                    else if (n == numVerts) src = (std::size_t)indices[oldCorner];
                    else if (n == faceCounts.size()) src = f;
                    else if (n >= 1) src = 0;
                    if (src < n) {
                        flat[(off + (std::size_t)k) * 2 + 0] = vals[(std::size_t)src][0];
                        flat[(off + (std::size_t)k) * 2 + 1] = vals[(std::size_t)src][1];
                    }
                }
                off += (std::size_t)std::max(0, c);
            }
            md["uvs"] = buffers.addF32(flat.data(), flat.size());
            md["hasUVs"] = true;
            md["texCoordComponents"] = 2;
        }

        VtValue colorValue;
        if (getPrimvar(prim, "displayColor", colorValue) &&
            colorValue.IsHolding<VtArray<GfVec3f>>()) {
            const VtArray<GfVec3f>& vals = colorValue.UncheckedGet<VtArray<GfVec3f>>();
            std::vector<float> flat(cornerTotal * 3, 1.0f);
            std::size_t off = 0;
            const std::size_t n = vals.size();
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t oldCorner = off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                    std::size_t src = 0;
                    if (n == cornerTotal) src = oldCorner;
                    else if (n == numVerts) src = (std::size_t)indices[oldCorner];
                    else if (n == faceCounts.size()) src = f;
                    else if (n >= 1) src = 0;
                    if (src < n) {
                        flat[(off + (std::size_t)k) * 3 + 0] = vals[(std::size_t)src][0];
                        flat[(off + (std::size_t)k) * 3 + 1] = vals[(std::size_t)src][1];
                        flat[(off + (std::size_t)k) * 3 + 2] = vals[(std::size_t)src][2];
                    }
                }
                off += (std::size_t)std::max(0, c);
            }
            md["vertexColors"] = buffers.addF32(flat.data(), flat.size());
            md["hasVertexColors"] = true;
        }

        const int idx = (int)meshes.size();
        meshes.push_back(md);
        return idx;
    }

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

    void walk(const UsdPrim& prim, int parent) {
        if (!subtreeHasGeo(prim)) return;
        if (prim.IsA<UsdGeomMesh>()) {
            const int mi = emitMesh(prim);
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
        std::cout << "usdhelper_native 0.3.0  usd 26.11\n";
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

    std::string unsupported;
    if (unsupportedFeature(stage, unsupported)) {
        std::cerr << "usdhelper_native: fallback required (" << unsupported << ")\n";
        return 3;
    }

    Emitter em;
    em.stage = stage;
    em.baseDir = std::filesystem::absolute(std::filesystem::path(input)).parent_path().string();
    em.upAxis = UsdGeomGetStageUpAxis(stage).GetString();
    em.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
    em.tps = stage->GetTimeCodesPerSecond();
    if (em.tps <= 1e-9) em.tps = 24.0;

    if (haveTime) {
        em.tc = UsdTimeCode(timeCode);
    } else if (stage->HasAuthoredTimeCodeRange()) {
        em.tc = UsdTimeCode(stage->GetStartTimeCode());
    } else {
        em.tc = UsdTimeCode::Default();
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

    json manifest;
    manifest["format"] = "natron-geoarchive";
    manifest["version"] = 1;
    manifest["generator"] = json{{"name", "usdhelper"}, {"version", "0.3.0-native"}, {"usd", "26.11"}};
    manifest["source"] = absolutePath(input);
    manifest["upAxis"] = em.upAxis;
    manifest["metersPerUnit"] = em.metersPerUnit;
    manifest["timeCodeUsed"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    manifest["timeCodesPerSecond"] = em.tps;
    float root[16];
    rootMatrix(em.upAxis, em.metersPerUnit, root);
    manifest["rootMatrix"] = json::array();
    for (int i = 0; i < 16; ++i) manifest["rootMatrix"].push_back(root[i]);
    manifest["animTimeBegin"] = 0.0;
    manifest["animTimeEnd"] = 0.0;
    manifest["reverseWinding"] = false;
    manifest["nodes"] = em.nodes;
    manifest["meshes"] = em.meshes;
    manifest["materials"] = em.materials;
    manifest["instancers"] = json::array();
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
    stats["instancers"] = 0;
    stats["buffers"] = em.buffers.size;
    stats["json"] = jsonLen;
    stats["seconds"] = seconds;
    stats["upAxis"] = em.upAxis;
    stats["metersPerUnit"] = em.metersPerUnit;
    stats["timeCode"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    writeReport(reportPath, stats);
    std::cerr << "usdhelper_native: " << input << " -> " << output << "  " << stats.dump() << "\n";
    return 0;
}





