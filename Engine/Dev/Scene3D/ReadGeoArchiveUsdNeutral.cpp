/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// OpenUSD out-of-process helper bridge + neutral-archive reader. See
// Engine/Dev/OPENUSD-SCOPE.md and tools/usdhelper/NEUTRAL-ARCHIVE.md.

#include "ReadGeoImport.h"

#include "../../../libs/tinyusdz/src/external/jsonhpp/nlohmann/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#  include <sys/stat.h>
#  include <windows.h>
#  define NATRON_POPEN _popen
#  define NATRON_PCLOSE _pclose
#else
#  include <sys/stat.h>
#  include <sys/wait.h>
#  define NATRON_POPEN popen
#  define NATRON_PCLOSE pclose
#endif

NATRON_NAMESPACE_ENTER

namespace {

using nlohmann::json;

bool
envTruthy(const char* name)
{
    const char* v = std::getenv(name);
    if (!v || !*v) return false;
    return !(std::strcmp(v, "0") == 0 || std::strcmp(v, "false") == 0 ||
             std::strcmp(v, "FALSE") == 0 || std::strcmp(v, "no") == 0);
}

std::string
envOrEmpty(const char* name)
{
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : std::string();
}

std::string
tempDir()
{
#ifdef _WIN32
    std::string t = envOrEmpty("TEMP");
    if (t.empty()) t = envOrEmpty("TMP");
    if (t.empty()) t = "C:/Windows/Temp";
    return t;
#else
    std::string t = envOrEmpty("TMPDIR");
    return t.empty() ? std::string("/tmp") : t;
#endif
}

// FNV-1a over the source path + mtime + size: stable per file version.
unsigned long long
fnv1a(const std::string& s)
{
    unsigned long long h = 1469598103934665603ULL;
    for (std::size_t i = 0; i < s.size(); ++i) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string
cacheKey(const std::string& path)
{
    std::string key = path;
    struct stat st;
    if (stat(path.c_str(), &st) == 0) {
        key += "|" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string((long long)st.st_mtime);
    }
    return std::to_string(fnv1a(key));
}

std::string
quote(const std::string& s)
{
    return std::string("\"") + s + "\"";
}

// Launch the helper, capturing stdout/stderr to `logPath`. Returns the exit
// code (or -1 when the process could not start).
int
runHelper(const std::string& py, const std::string& script,
          const std::string& src, const std::string& out,
          const std::string& logPath)
{
#ifdef _WIN32
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hlog = CreateFileA(logPath.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hlog == INVALID_HANDLE_VALUE) return -1;
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::string cmdLine = quote(py) + " " + quote(script) +
                          " --input " + quote(src) + " --out " + quote(out);
    std::vector<char> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back('\0');

    // Clear Natron's embedded-Python env for the child (updates the process
    // environment block CreateProcess inherits).
    const char* oh = std::getenv("PYTHONHOME");
    const char* op = std::getenv("PYTHONPATH");
    const std::string savedHome = oh ? oh : "";
    const std::string savedPath = op ? op : "";
    _putenv_s("PYTHONHOME", "");
    _putenv_s("PYTHONPATH", "");

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(py.c_str(), cmd.data(), NULL, NULL, TRUE,
                                   CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    int rc = -1;
    if (ok) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = (int)code;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    _putenv_s("PYTHONHOME", savedHome.c_str());
    _putenv_s("PYTHONPATH", savedPath.c_str());
    CloseHandle(hlog);
    return rc;
#else
    const std::string cmd = quote(py) + " " + quote(script) +
                            " --input " + quote(src) + " --out " + quote(out) +
                            " > " + quote(logPath) + " 2>&1";
    return std::system(cmd.c_str());
#endif
}

std::size_t
bufOffset(const json& d)
{
    return d.is_object() ? (std::size_t)d.value("offset", 0) : 0;
}

std::size_t
bufCount(const json& d)
{
    return d.is_object() ? (std::size_t)d.value("count", 0) : 0;
}

std::vector<float>
getF32(const json& obj, const char* key, const std::vector<unsigned char>& bin)
{
    std::vector<float> out;
    if (!obj.contains(key) || obj[key].is_null()) return out;
    const json& d = obj[key];
    const std::size_t off = bufOffset(d), cnt = bufCount(d);
    if (off + cnt * sizeof(float) > bin.size()) return out;
    out.resize(cnt);
    if (cnt) std::memcpy(out.data(), bin.data() + off, cnt * sizeof(float));
    return out;
}

std::vector<int>
getI32(const json& obj, const char* key, const std::vector<unsigned char>& bin)
{
    std::vector<int> out;
    if (!obj.contains(key) || obj[key].is_null()) return out;
    const json& d = obj[key];
    const std::size_t off = bufOffset(d), cnt = bufCount(d);
    if (off + cnt * sizeof(int) > bin.size()) return out;
    out.resize(cnt);
    if (cnt) std::memcpy(out.data(), bin.data() + off, cnt * sizeof(int));
    return out;
}

double
jnum(const json& o, const char* k, double def)
{
    return (o.contains(k) && o[k].is_number()) ? o[k].get<double>() : def;
}

bool
jbool(const json& o, const char* k, bool def)
{
    return (o.contains(k) && o[k].is_boolean()) ? o[k].get<bool>() : def;
}

std::string
jstr(const json& o, const char* k, const std::string& def = std::string())
{
    return (o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : def;
}

void
fillFloat3(const json& o, const char* k, double out[3])
{
    if (!o.contains(k) || !o[k].is_array() || o[k].size() < 3) return;
    for (int i = 0; i < 3; ++i) {
        if (o[k][i].is_number()) out[i] = o[k][i].get<double>();
    }
}

} // anonymous namespace

bool
usdOpenUsdHelperEnabled()
{
    return envTruthy("NATRON_USD_OPENUSD");
}

GeoArchiveResult
loadUsdNeutralArchive(const std::string& neutralPath, std::string& err)
{
    GeoArchiveResult result;
    err.clear();

    std::ifstream in(neutralPath.c_str(), std::ios::binary);
    if (!in) {
        err = "cannot open neutral archive " + neutralPath;
        return result;
    }
    char magic[8];
    in.read(magic, 8);
    if (!in || std::memcmp(magic, "USDARC1\n", 8) != 0) {
        err = "bad neutral archive magic";
        return result;
    }
    unsigned long long jsonLen = 0;
    in.read(reinterpret_cast<char*>(&jsonLen), sizeof(jsonLen));
    if (!in) {
        err = "truncated neutral archive header";
        return result;
    }
    std::vector<char> jsonBytes((std::size_t)jsonLen);
    if (jsonLen && !in.read(jsonBytes.data(), (std::streamsize)jsonLen)) {
        err = "truncated neutral archive JSON";
        return result;
    }
    std::vector<unsigned char> bin;
    {
        in.seekg(0, std::ios::end);
        const std::streamoff endPos = in.tellg();
        in.seekg((std::streamoff)(16 + jsonLen), std::ios::beg);
        const std::streamoff remain = endPos - (std::streamoff)(16 + jsonLen);
        if (remain > 0) {
            bin.resize((std::size_t)remain);
            in.read(reinterpret_cast<char*>(bin.data()), (std::streamsize)remain);
        }
    }

    json m;
    try {
        m = json::parse(jsonBytes.begin(), jsonBytes.end());
    } catch (const std::exception& e) {
        err = std::string("neutral archive JSON parse failed: ") + e.what();
        return result;
    }
    if (!m.is_object() || jstr(m, "format") != "natron-geoarchive") {
        err = "not a natron-geoarchive manifest";
        return result;
    }

    if (m.contains("rootMatrix") && m["rootMatrix"].is_array() && m["rootMatrix"].size() == 16) {
        result.rootMatrix.resize(16);
        for (int i = 0; i < 16; ++i) {
            result.rootMatrix[i] = m["rootMatrix"][i].is_number()
                ? m["rootMatrix"][i].get<float>() : 0.0f;
        }
    }
    result.animTimeBegin = jnum(m, "animTimeBegin", 0.0);
    result.animTimeEnd = jnum(m, "animTimeEnd", 0.0);
    result.reverseWinding = jbool(m, "reverseWinding", false);

    // materials
    if (m.contains("materials") && m["materials"].is_array()) {
        for (const json& jm : m["materials"]) {
            GeoImportMaterial mat;
            mat.present = jbool(jm, "present", true);
            mat.name = jstr(jm, "name");
            fillFloat3(jm, "baseColor", mat.baseColor);
            mat.roughness = jnum(jm, "roughness", mat.roughness);
            mat.metallic = jnum(jm, "metallic", mat.metallic);
            mat.specular = jnum(jm, "specular", mat.specular);
            fillFloat3(jm, "emission", mat.emission);
            mat.emissionStrength = jnum(jm, "emissionStrength", mat.emissionStrength);
            mat.transmission = jnum(jm, "transmission", mat.transmission);
            mat.ior = jnum(jm, "ior", mat.ior);
            mat.diffuseMapPath = jstr(jm, "diffuseMapPath");
            mat.opacityMapPath = jstr(jm, "opacityMapPath");
            mat.opacity = jnum(jm, "opacity", mat.opacity);
            mat.textureUsesAlpha = jbool(jm, "textureUsesAlpha", false);
            mat.metallicRoughnessMapPath = jstr(jm, "metallicRoughnessMapPath");
            mat.roughnessMapChannel = (int)jnum(jm, "roughnessMapChannel", mat.roughnessMapChannel);
            mat.metallicMapChannel = (int)jnum(jm, "metallicMapChannel", mat.metallicMapChannel);
            mat.normalMapPath = jstr(jm, "normalMapPath");
            mat.baseColorFromVertexColor = jbool(jm, "baseColorFromVertexColor", false);
            mat.ormMetallicEnabled = jbool(jm, "ormMetallicEnabled", true);
            result.materials.push_back(mat);
        }
    }

    // meshes
    if (m.contains("meshes") && m["meshes"].is_array()) {
        for (const json& jmesh : m["meshes"]) {
            GeoArchiveMeshData md;
            md.materialIndex = (int)jnum(jmesh, "material", -1);
            md.skinIndex = (int)jnum(jmesh, "skin", -1);
            MeshDataPtr mesh(new MeshData());
            mesh->vertices = getF32(jmesh, "vertices", bin);
            mesh->faceIndices = getI32(jmesh, "faceIndices", bin);
            mesh->faceCounts = getI32(jmesh, "faceCounts", bin);
            mesh->uvs = getF32(jmesh, "uvs", bin);
            mesh->vertexColors = getF32(jmesh, "vertexColors", bin);
            mesh->hasUVs = jbool(jmesh, "hasUVs", !mesh->uvs.empty());
            mesh->texCoordComponents = (int)jnum(jmesh, "texCoordComponents",
                                                 mesh->hasUVs ? 2 : 0);
            mesh->hasVertexColors = jbool(jmesh, "hasVertexColors",
                                          !mesh->vertexColors.empty());
            mesh->vertexColorsAreMaterial = jbool(jmesh, "vertexColorsAreMaterial", false);
            mesh->numVertices = mesh->vertices.size() / 3;
            mesh->numFaces = mesh->faceCounts.size();
            mesh->transform[0] = 1.f; mesh->transform[1] = 0.f; mesh->transform[2] = 0.f; mesh->transform[3] = 0.f;
            mesh->transform[4] = 0.f; mesh->transform[5] = 1.f; mesh->transform[6] = 0.f; mesh->transform[7] = 0.f;
            mesh->transform[8] = 0.f; mesh->transform[9] = 0.f; mesh->transform[10] = 1.f; mesh->transform[11] = 0.f;
            mesh->transform[12] = 0.f; mesh->transform[13] = 0.f; mesh->transform[14] = 0.f; mesh->transform[15] = 1.f;
            if (mesh->numVertices > 0 && mesh->numFaces > 0) {
                importBuildEdgeIndices(mesh.get());
            }
            md.mesh = mesh;
            result.meshes.push_back(md);
        }
    }

    // nodes
    if (m.contains("nodes") && m["nodes"].is_array()) {
        for (const json& jn : m["nodes"]) {
            GeoArchiveNodeData nd;
            nd.fullPath = jstr(jn, "path");
            nd.name = jstr(jn, "name");
            nd.parentIndex = (int)jnum(jn, "parent", -1);
            nd.isMesh = jbool(jn, "isMesh", false);
            nd.meshIndex = (int)jnum(jn, "meshIndex", -1);
            nd.isInstancer = jbool(jn, "isInstancer", false);
            nd.instancerIndex = (int)jnum(jn, "instancerIndex", -1);
            nd.isInstancerPrototype = (jstr(jn, "role") == "prototype");
            nd.hasTrs = jbool(jn, "hasTrs", false);
            nd.chanTr = (int)jnum(jn, "chanTr", -1);
            nd.chanRot = (int)jnum(jn, "chanRot", -1);
            nd.chanSc = (int)jnum(jn, "chanSc", -1);
            nd.chanWeights = (int)jnum(jn, "chanWeights", -1);
            geoArchiveMatIdentity(nd.localMatrix);
            if (jn.contains("matrix") && jn["matrix"].is_array() && jn["matrix"].size() == 16) {
                for (int i = 0; i < 16; ++i) {
                    nd.localMatrix[i] = jn["matrix"][i].is_number()
                        ? jn["matrix"][i].get<float>() : 0.0f;
                }
            }
            result.nodes.push_back(nd);
        }
    }

    // instancers
    if (m.contains("instancers") && m["instancers"].is_array()) {
        for (const json& ji : m["instancers"]) {
            GeoArchiveInstancerData inst;
            inst.name = jstr(ji, "name");
            inst.fullPath = jstr(ji, "path");
            if (ji.contains("prototypes") && ji["prototypes"].is_array()) {
                for (const json& jp : ji["prototypes"]) {
                    GeoArchiveInstancerPrototype proto;
                    if (jp.contains("meshIndices") && jp["meshIndices"].is_array()) {
                        for (const json& mi : jp["meshIndices"]) {
                            if (mi.is_number()) proto.meshIndices.push_back(mi.get<int>());
                        }
                    }
                    proto.restTransforms = getF32(jp, "transforms", bin);
                    inst.prototypes.push_back(proto);
                }
            }
            result.instancers.push_back(inst);
        }
    }

    // scene objects
    if (m.contains("sceneObjects") && m["sceneObjects"].is_array()) {
        for (const json& jo : m["sceneObjects"]) {
            GeoArchiveSceneObject so;
            so.path = jstr(jo, "path");
            so.name = jstr(jo, "name");
            so.type = jstr(jo, "type");
            result.sceneObjects.push_back(so);
        }
    }

    if (result.nodes.empty()) {
        err = "neutral archive contains no nodes";
        return result;
    }
    result.ok = true;
    return result;
}

GeoArchiveResult
loadUsdArchiveViaOpenUsdHelper(const std::string& sourcePath, std::string& err)
{
    GeoArchiveResult result;
    err.clear();

    const std::string py = envOrEmpty("NATRON_USD_HELPER_PY");
    const std::string script = envOrEmpty("NATRON_USD_HELPER_SCRIPT");
    if (py.empty() || script.empty()) {
        err = "OpenUSD helper not configured "
              "(set NATRON_USD_HELPER_PY and NATRON_USD_HELPER_SCRIPT)";
        return result;
    }

    const std::string outPath = tempDir() + "/natron_usd_" + cacheKey(sourcePath) + ".usdarc";
    const std::string logPath = outPath + ".log";

    const int rc = runHelper(py, script, sourcePath, outPath, logPath);
    std::string log;
    {
        std::ifstream lf(logPath.c_str(), std::ios::binary);
        if (lf) {
            log.assign((std::istreambuf_iterator<char>(lf)),
                       std::istreambuf_iterator<char>());
        }
    }
    if (rc != 0) {
        err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
        std::size_t nl = log.find_last_not_of(" \t\r\n");
        if (nl != std::string::npos) err += ": " + log.substr(0, nl + 1);
        return result;
    }
    if (std::getenv("NATRON_DEBUG_GEOIO") && !log.empty()) {
        std::fprintf(stderr, "[GEOIO] OpenUSD helper: %s\n", log.c_str());
    }

    result = loadUsdNeutralArchive(outPath, err);
    if (!result.ok && err.empty()) err = "OpenUSD helper produced no archive";
    return result;
}

NATRON_NAMESPACE_EXIT
