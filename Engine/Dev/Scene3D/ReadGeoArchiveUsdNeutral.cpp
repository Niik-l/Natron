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

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#  include <sys/stat.h>
#  include <windows.h>
#  define NATRON_POPEN _popen
#  define NATRON_PCLOSE _pclose
#else
#  include <sys/stat.h>
#  include <sys/wait.h>
#  include <unistd.h>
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
normalizeCachePath(std::string p)
{
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
#ifdef _WIN32
    for (std::size_t i = 0; i < p.size(); ++i) {
        p[i] = (char)std::tolower((unsigned char)p[i]);
    }
#endif
    return p;
}

std::string
absoluteCachePath(const std::string& p)
{
#ifdef _WIN32
    char buf[4096];
    const DWORD n = GetFullPathNameA(p.c_str(), (DWORD)sizeof(buf), buf, NULL);
    if (n > 0 && n < (DWORD)sizeof(buf)) return std::string(buf, n);
#endif
    return p;
}

unsigned long long
fileContentHash(const std::string& p)
{
    std::ifstream in(p.c_str(), std::ios::binary);
    if (!in) return 0;
    char buf[65536];
    unsigned long long h = 1469598103934665603ULL;
    while (in) {
        in.read(buf, (std::streamsize)sizeof(buf));
        const std::streamsize n = in.gcount();
        for (std::streamsize i = 0; i < n; ++i) {
            h ^= (unsigned char)buf[i];
            h *= 1099511628211ULL;
        }
    }
    return h;
}

std::string
cacheKey(const std::string& path, const std::string& helperScript = std::string(),
         const std::string& nativeHelper = std::string())
{
    const std::string source = absoluteCachePath(path);
    std::string key = normalizeCachePath(source);
    struct stat st;
    if (stat(source.c_str(), &st) == 0) {
        key += "|" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string((long long)st.st_mtime);
    }
    // The archive encodes the helper's interpretation (materials, lights,
    // animation). Hash the helper CONTENT (not its mtime): copying an identical
    // helper during install must not invalidate every large scene's cache.
    if (!helperScript.empty() && stat(helperScript.c_str(), &st) == 0) {
        key += "|h" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string(fileContentHash(helperScript));
    }
    if (!nativeHelper.empty() && stat(nativeHelper.c_str(), &st) == 0) {
        key += "|n" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string(fileContentHash(nativeHelper));
    }
    return std::to_string(fnv1a(key));
}

// Keep the USD archive cache bounded. A 10M-vertex scene archive is ~880 MB,
// and a helper edit used to leave every old version behind. Keep at most
// ~4 GB of natron_usd_*.usdarc in %TEMP% (never the file just used).
void
cleanupArchiveCache(const std::string& keepPath)
{
#ifdef _WIN32
    const std::string spec = tempDir() + "/natron_usd_*.usdarc";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    struct Ent {
        std::string path;
        unsigned long long size;
        FILETIME time;
    };
    std::vector<Ent> ents;
    const std::string keep = normalizeCachePath(keepPath);
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        Ent e;
        e.path = tempDir() + "/" + fd.cFileName;
        e.size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.time = fd.ftLastWriteTime;
        if (normalizeCachePath(e.path) == keep) continue;
        ents.push_back(e);
    } while (FindNextFileA(h, &fd));
    FindClose(h);

    struct OlderFirst {
        bool operator()(const Ent& a, const Ent& b) const {
            return CompareFileTime(&a.time, &b.time) < 0;
        }
    };
    std::sort(ents.begin(), ents.end(), OlderFirst());
    unsigned long long total = 0;
    for (std::size_t i = 0; i < ents.size(); ++i) total += ents[i].size;
    const unsigned long long cap = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    for (std::size_t i = 0; i < ents.size() && total > cap; ++i) {
        if (std::remove(ents[i].path.c_str()) == 0) {
            std::remove((ents[i].path + ".log").c_str());
            total -= ents[i].size;
        }
    }
#else
    (void)keepPath;
#endif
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
          const std::string& logPath,
          const std::function<bool(double)>* progress = nullptr)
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
        // Poll instead of waiting forever: the progress callback releases the
        // node mutex, pumps the GUI event loop (so the UI stays responsive
        // while the helper composes/serializes a large scene) and reports
        // cancellation. The helper is an independent process, so it can be
        // terminated safely.
        bool cancelled = false;
        for (;;) {
            const DWORD w = WaitForSingleObject(pi.hProcess, 100);
            if (w == WAIT_OBJECT_0) break;
            if (w != WAIT_TIMEOUT) break;
            if (progress && !(*progress)(0.05)) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = cancelled ? -2 : (int)code;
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

int
runNativeHelper(const std::string& native,
                const std::string& src, const std::string& out,
                const std::string& logPath,
                const std::function<bool(double)>* progress = nullptr)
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

    std::string cmdLine = quote(native) +
                          " --input " + quote(src) + " --out " + quote(out);
    std::vector<char> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back('\0');

    const char* oldPluginPath = std::getenv("PXR_PLUGINPATH_NAME");
    const std::string savedPluginPath = oldPluginPath ? oldPluginPath : "";
    const std::size_t slash = native.find_last_of("/\\");
    if (slash != std::string::npos) {
        const std::string dir = native.substr(0, slash);
        const std::string plug = dir + "/python/Lib/site-packages/pxr/pluginfo";
        _putenv_s("PXR_PLUGINPATH_NAME", plug.c_str());
    }

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(native.c_str(), cmd.data(), NULL, NULL, TRUE,
                                   CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    _putenv_s("PXR_PLUGINPATH_NAME", savedPluginPath.c_str());
    int rc = -1;
    if (ok) {
        bool cancelled = false;
        for (;;) {
            const DWORD w = WaitForSingleObject(pi.hProcess, 100);
            if (w == WAIT_OBJECT_0) break;
            if (w != WAIT_TIMEOUT) break;
            if (progress && !(*progress)(0.05)) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = cancelled ? -2 : (int)code;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(hlog);
    return rc;
#else
    const std::string cmd = quote(native) +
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

void
fillTimes(const json& o, std::vector<double>& out)
{
    out.clear();
    if (!o.contains("times") || !o["times"].is_array()) return;
    const json& arr = o["times"];
    out.reserve(arr.size());
    for (const json& t : arr) {
        if (t.is_number()) out.push_back(t.get<double>());
    }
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

bool
fileExists(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// Directory of the running executable (forward slashes). Used to discover the
// bundled helper at <install>/bin/usdhelper (App/Natron.exe and
// Renderer/NatronRenderer.exe both sit one level under <install>).
std::string
executableDir()
{
#ifdef _WIN32
    char buf[4096];
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
    if (n == 0 || n >= (DWORD)sizeof(buf)) return std::string();
    std::string p(buf, n);
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
    const std::size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return std::string();
    buf[n] = '\0';
    std::string p(buf);
    const std::size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#endif
}

// Resolve the helper interpreter + script. Explicit env vars win; otherwise
// fall back to the staged bundle (<exe dir>/../bin/usdhelper). Leaves both
// empty when neither is available.
void
resolveHelperPaths(std::string& py, std::string& script)
{
    py = envOrEmpty("NATRON_USD_HELPER_PY");
    script = envOrEmpty("NATRON_USD_HELPER_SCRIPT");
    if (!py.empty() && !script.empty()) return;

    const std::string exeDir = executableDir();
    if (exeDir.empty()) return;
    const std::size_t slash = exeDir.find_last_of('/');
    const std::string parent = (slash == std::string::npos)
        ? exeDir : exeDir.substr(0, slash);
    const std::string base = parent + "/bin/usdhelper";

    if (script.empty()) {
        const std::string s = base + "/usdhelper.py";
        if (fileExists(s)) script = s;
    }
    if (py.empty()) {
#ifdef _WIN32
        const std::string p = base + "/python/python.exe";
#else
        const std::string p = base + "/python/bin/python3";
#endif
        if (fileExists(p)) py = p;
    }
}

// Resolve the native (MSVC/OpenUSD) helper. It is optional: when present it
// handles static mesh scenes; anything it does not support exits with code 3
// and the caller falls back to the Python helper.
void
resolveNativeHelper(std::string& native)
{
    native = envOrEmpty("NATRON_USD_HELPER_NATIVE");
    if (!native.empty() && fileExists(native)) return;
    native.clear();

    const std::string exeDir = executableDir();
    if (exeDir.empty()) return;
    const std::size_t slash = exeDir.find_last_of('/');
    const std::string parent = (slash == std::string::npos)
        ? exeDir : exeDir.substr(0, slash);
    const std::string p = parent + "/bin/usdhelper/usdhelper_native.exe";
    if (fileExists(p)) native = p;
}

} // anonymous namespace

bool
usdOpenUsdHelperEnabled()
{
    // Explicit NATRON_USD_OPENUSD wins (1/0). Otherwise enable automatically
    // when the helper is staged/configured - fresh installs get OpenUSD by
    // default, dev builds without a staged helper keep using tinyusdz.
    const char* v = std::getenv("NATRON_USD_OPENUSD");
    if (v && *v) return envTruthy("NATRON_USD_OPENUSD");
    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    return !native.empty() || (!py.empty() && !script.empty());
}

GeoArchiveResult
loadUsdNeutralArchive(const std::string& neutralPath, std::string& err,
                      const std::function<bool(double)>* progress)
{
    GeoArchiveResult result;
    err.clear();

    auto report = [progress](double t) -> bool {
        return !progress || (*progress)(t);
    };

    const bool dbg = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    const std::chrono::steady_clock::time_point tStart =
        std::chrono::steady_clock::now();
    auto stamp = [dbg, tStart](const char* what) {
        if (!dbg) return;
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tStart;
        std::fprintf(stderr, "[GEOIO] neutral %-12s %.3fs\n", what, d.count());
    };
    stamp("begin");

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

    stamp("read");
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

    stamp("json");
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

    if (!report(0.05)) {
        err = "cancelled";
        return result;
    }

    // meshes
    if (m.contains("meshes") && m["meshes"].is_array()) {
        const json& jmeshes = m["meshes"];
        const std::size_t meshCount = jmeshes.size();
        // Decode one mesh from the (const) JSON manifest + shared binary blob.
        // Safe to run concurrently: every call reads the same immutable data
        // and writes only its own result element.
        auto decodeMesh = [&bin](const json& jmesh, GeoArchiveMeshData& md) {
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
            // Edge indices are built lazily by the 3D viewport (wireframe
            // only); building them for every mesh here doubled the open time
            // of multi-million-face USD assemblies.
            if (jmesh.contains("anim") && jmesh["anim"].is_object()) {
                const json& ja = jmesh["anim"];
                fillTimes(ja, md.animTimes);
                md.animPoints = getF32(ja, "points", bin);
            }
            md.mesh = mesh;
        };

        // Small files stay serial (thread startup costs more than the decode).
        const unsigned hw = std::thread::hardware_concurrency();
        std::size_t nthreads = (std::size_t)(hw ? hw : 4u);
        if (nthreads > 8) nthreads = 8;
        if (meshCount < 16 || bin.size() < (16ull << 20)) nthreads = 1;

        if (nthreads <= 1) {
            for (std::size_t i = 0; i < meshCount; ++i) {
                if ((i & 31) == 0) {
                    const double t = 0.05 + 0.90 *
                        ((double)i / (double)(meshCount ? meshCount : 1));
                    if (!report(t)) {
                        err = "cancelled";
                        return result;
                    }
                }
                GeoArchiveMeshData md;
                decodeMesh(jmeshes[i], md);
                result.meshes.push_back(md);
            }
        } else {
            result.meshes.resize(meshCount);
            std::atomic<std::size_t> nextIdx(0);
            std::atomic<std::size_t> doneCount(0);
            std::atomic<bool> cancelFlag(false);
            std::vector<std::thread> workers;
            workers.reserve(nthreads);
            for (std::size_t t = 0; t < nthreads; ++t) {
                workers.emplace_back([&]() {
                    for (;;) {
                        if (cancelFlag.load(std::memory_order_relaxed)) return;
                        const std::size_t i =
                            nextIdx.fetch_add(1, std::memory_order_relaxed);
                        if (i >= meshCount) return;
                        decodeMesh(jmeshes[i], result.meshes[i]);
                        doneCount.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            }
            // Pump the (GUI-thread) progress callback from this thread while
            // the workers decode; cancellation stops new work.
            if (progress) {
                while (doneCount.load(std::memory_order_relaxed) < meshCount) {
                    const double t = 0.05 + 0.90 *
                        ((double)doneCount.load(std::memory_order_relaxed) /
                         (double)meshCount);
                    if (!report(t)) {
                        cancelFlag.store(true);
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
            for (std::size_t t = 0; t < workers.size(); ++t) {
                workers[t].join();
            }
            if (cancelFlag.load()) {
                err = "cancelled";
                return result;
            }
        }
    }

    stamp("meshes");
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
            if (jn.contains("anim") && jn["anim"].is_object()) {
                const json& ja = jn["anim"];
                fillTimes(ja, nd.animTimes);
                nd.animMatrices = getF32(ja, "matrices", bin);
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
                    proto.fullPath = jstr(jp, "path");
                    proto.name = jstr(jp, "name");
                    proto.instanceCount = (int)jnum(jp, "instanceCount", 0);
                    if (jp.contains("meshIndices") && jp["meshIndices"].is_array()) {
                        for (const json& mi : jp["meshIndices"]) {
                            if (mi.is_number()) proto.meshIndices.push_back(mi.get<int>());
                        }
                    }
                    if (jp.contains("meshPaths") && jp["meshPaths"].is_array()) {
                        for (const json& mp : jp["meshPaths"]) {
                            proto.meshPaths.push_back(mp.is_string() ? mp.get<std::string>() : std::string());
                        }
                    }
                    if (jp.contains("meshNames") && jp["meshNames"].is_array()) {
                        for (const json& mn : jp["meshNames"]) {
                            proto.meshNames.push_back(mn.is_string() ? mn.get<std::string>() : std::string());
                        }
                    }
                    proto.restTransforms = getF32(jp, "transforms", bin);
                    inst.prototypes.push_back(proto);
                }
            }
            result.instancers.push_back(inst);
        }
    }
    if (dbg) {
        for (std::size_t ii = 0; ii < result.instancers.size(); ++ii) {
            const GeoArchiveInstancerData& inst = result.instancers[ii];
            int total = 0;
            for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
                const GeoArchiveInstancerPrototype& p = inst.prototypes[pi];
                total += (p.instanceCount > 0) ? p.instanceCount
                                               : (int)(p.restTransforms.size() / 16);
            }
            std::fprintf(stderr, "[GEOIO] instancer %zu '%s' prototypes=%zu instances=%d",
                         ii, inst.fullPath.c_str(), inst.prototypes.size(), total);
            if (!inst.prototypes.empty()) {
                std::fprintf(stderr, " first='%s' meshes=%zu",
                             inst.prototypes[0].fullPath.c_str(),
                             inst.prototypes[0].meshIndices.size());
            }
            std::fprintf(stderr, "\n");
        }
    }

    stamp("nodes+inst");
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
    if (!report(0.99)) {
        err = "cancelled";
        return result;
    }
    result.ok = true;
    report(1.0);
    return result;
}

namespace {

bool
readNeutralManifest(const std::string& neutralPath, json& m, std::string& err)
{
    err.clear();
    std::ifstream in(neutralPath.c_str(), std::ios::binary);
    if (!in) {
        err = "cannot open neutral archive " + neutralPath;
        return false;
    }
    char magic[8];
    in.read(magic, 8);
    if (!in || std::memcmp(magic, "USDARC1\n", 8) != 0) {
        err = "bad neutral archive magic";
        return false;
    }
    unsigned long long jsonLen = 0;
    in.read(reinterpret_cast<char*>(&jsonLen), sizeof(jsonLen));
    if (!in) {
        err = "truncated neutral archive header";
        return false;
    }
    std::vector<char> jsonBytes((std::size_t)jsonLen);
    if (jsonLen && !in.read(jsonBytes.data(), (std::streamsize)jsonLen)) {
        err = "truncated neutral archive JSON";
        return false;
    }
    try {
        m = json::parse(jsonBytes.begin(), jsonBytes.end());
    } catch (const std::exception& e) {
        err = std::string("neutral archive JSON parse failed: ") + e.what();
        return false;
    }
    if (!m.is_object() || jstr(m, "format") != "natron-geoarchive") {
        err = "not a natron-geoarchive manifest";
        return false;
    }
    return true;
}

void
fillFloatArray(const json& o, const char* k, float* out, int n)
{
    if (!o.contains(k) || !o[k].is_array() || (int)o[k].size() < n) return;
    for (int i = 0; i < n; ++i) {
        if (o[k][i].is_number()) out[i] = o[k][i].get<float>();
    }
}

} // namespace

bool
listUsdSceneObjectsViaHelper(const std::string& sourcePath,
                             std::vector<GeoArchiveCameraData>* cameras,
                             std::vector<GeoArchiveLightData>* lights,
                             std::string& err)
{
    err.clear();
    if (cameras) cameras->clear();
    if (lights) lights->clear();

    if (!usdOpenUsdHelperEnabled()) {
        err = "OpenUSD helper is not enabled";
        return false;
    }
    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty() && (py.empty() || script.empty())) {
        err = "OpenUSD helper not found (set NATRON_USD_HELPER_PY/"
              "NATRON_USD_HELPER_SCRIPT or stage bin/usdhelper)";
        return false;
    }

    // Reuse the archive the geometry load already produced for this file
    // version; only spawn the helper when it is absent.
    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    struct stat st;
    if (stat(outPath.c_str(), &st) != 0) {
        const std::string logPath = outPath + ".log";
        int rc = -1;
        if (!native.empty()) {
            rc = runNativeHelper(native, sourcePath, outPath, logPath);
            if (rc != 0) std::remove(outPath.c_str());
        }
        if (rc != 0 && !py.empty() && !script.empty()) {
            rc = runHelper(py, script, sourcePath, outPath, logPath);
        }
        if (rc != 0) {
            err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
            return false;
        }
    }

    json m;
    if (!readNeutralManifest(outPath, m, err)) {
        return false;
    }

    if (cameras && m.contains("cameras") && m["cameras"].is_array()) {
        for (const json& jc : m["cameras"]) {
            GeoArchiveCameraData c;
            c.path = jstr(jc, "path");
            c.name = jstr(jc, "name");
            fillFloatArray(jc, "world", c.world, 16);
            c.focalLength = jnum(jc, "focalLength", c.focalLength);
            c.hAperture = jnum(jc, "hAperture", c.hAperture);
            c.vAperture = jnum(jc, "vAperture", c.vAperture);
            c.nearClip = jnum(jc, "nearClip", c.nearClip);
            c.farClip = jnum(jc, "farClip", c.farClip);
            c.orthographic = jbool(jc, "orthographic", c.orthographic);
            c.shiftX = jnum(jc, "shiftX", c.shiftX);
            c.shiftY = jnum(jc, "shiftY", c.shiftY);
            c.sensorFit = (int)jnum(jc, "sensorFit", c.sensorFit);
            cameras->push_back(c);
        }
    }
    if (lights && m.contains("lights") && m["lights"].is_array()) {
        for (const json& jl : m["lights"]) {
            GeoArchiveLightData l;
            l.path = jstr(jl, "path");
            l.name = jstr(jl, "name");
            fillFloatArray(jl, "world", l.world, 16);
            l.kind = (int)jnum(jl, "kind", l.kind);
            fillFloat3(jl, "color", l.color);
            l.intensity = jnum(jl, "intensity", l.intensity);
            l.exposure = jnum(jl, "exposure", l.exposure);
            l.radius = jnum(jl, "radius", l.radius);
            l.width = jnum(jl, "width", l.width);
            l.height = jnum(jl, "height", l.height);
            l.length = jnum(jl, "length", l.length);
            l.angle = jnum(jl, "angle", l.angle);
            l.textureFile = jstr(jl, "textureFile");
            lights->push_back(l);
        }
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO] helper scene objects '%s': cameras=%d lights=%d\n",
                     sourcePath.c_str(), cameras ? (int)cameras->size() : 0,
                     lights ? (int)lights->size() : 0);
    }
    return true;
}

GeoArchiveResult
loadUsdArchiveViaOpenUsdHelper(const std::string& sourcePath, std::string& err,
                               const std::function<bool(double)>* progress)
{
    GeoArchiveResult result;
    err.clear();

    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty() && (py.empty() || script.empty())) {
        err = "OpenUSD helper not found (set NATRON_USD_HELPER_PY/"
              "NATRON_USD_HELPER_SCRIPT or stage bin/usdhelper)";
        return result;
    }

    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    const std::string logPath = outPath + ".log";

    // Reuse the archive for this exact source + helper version (repeated
    // loads / sequences skip the helper process entirely). A cancelled or
    // failed run removes its partial file, so existence means complete.
    struct stat st;
    const bool haveArchive = (stat(outPath.c_str(), &st) == 0);
    bool wroteArchive = false;

    auto runOnce = [&](void) -> int {
        int rc = -1;
        if (!native.empty()) {
            rc = runNativeHelper(native, sourcePath, outPath, logPath, progress);
            wroteArchive = true;
            if (rc == 0) {
                cleanupArchiveCache(outPath);
                return 0;
            }
            std::remove(outPath.c_str());
            if (rc == -2) return rc;
        }
        if (!py.empty() && !script.empty()) {
            rc = runHelper(py, script, sourcePath, outPath, logPath, progress);
            wroteArchive = true;
            if (rc != 0) {
                // Partial/truncated output must not be mistaken for a cache hit.
                std::remove(outPath.c_str());
            } else {
                // Bound the %TEMP% archive cache (~4 GB); large scenes are ~880 MB
                // each and old helper versions used to accumulate.
                cleanupArchiveCache(outPath);
            }
        }
        return rc;
    };

    const bool dbgUsd = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    const std::chrono::steady_clock::time_point tHelper =
        std::chrono::steady_clock::now();
    if (!haveArchive) {
        const int rc = runOnce();
        if (dbgUsd) {
            const std::chrono::duration<double> dh =
                std::chrono::steady_clock::now() - tHelper;
            std::fprintf(stderr, "[GEOIO] usd helper-run %.3fs\n", dh.count());
        }
        if (rc != 0) {
            if (rc == -2) {
                err = "cancelled";
                return result;
            }
            err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
            std::ifstream lf(logPath.c_str(), std::ios::binary);
            if (lf) {
                std::string log((std::istreambuf_iterator<char>(lf)),
                                std::istreambuf_iterator<char>());
                std::size_t nl = log.find_last_not_of(" \t\r\n");
                if (nl != std::string::npos) err += ": " + log.substr(0, nl + 1);
            }
            return result;
        }
        if (std::getenv("NATRON_DEBUG_GEOIO")) {
            std::ifstream lf(logPath.c_str(), std::ios::binary);
            if (lf) {
                std::string log((std::istreambuf_iterator<char>(lf)),
                                std::istreambuf_iterator<char>());
                if (!log.empty()) {
                    std::fprintf(stderr, "[GEOIO] OpenUSD helper: %s\n", log.c_str());
                }
            }
        }
    }

    const std::chrono::steady_clock::time_point tParse =
        std::chrono::steady_clock::now();
    result = loadUsdNeutralArchive(outPath, err, progress);
    if (dbgUsd) {
        const std::chrono::duration<double> dp =
            std::chrono::steady_clock::now() - tParse;
        std::fprintf(stderr, "[GEOIO] usd parse-total %.3fs (cached=%d)\n",
                     dp.count(), haveArchive ? 1 : 0);
    }
    if (!result.ok) {
        if (err == "cancelled") {
            if (wroteArchive) std::remove(outPath.c_str());
            return result;
        }
        // A cached archive from an older/incomplete run: drop it and retry the
        // helper once before giving up.
        if (haveArchive) {
            std::remove(outPath.c_str());
            const int rc = runOnce();
            if (rc != 0) {
                if (rc == -2) {
                    err = "cancelled";
                    return result;
                }
                err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
                return result;
            }
            result = loadUsdNeutralArchive(outPath, err, progress);
            if (!result.ok && err == "cancelled") {
                std::remove(outPath.c_str());
                return result;
            }
        }
    }
    if (!result.ok && err.empty()) err = "OpenUSD helper produced no archive";
    return result;
}

namespace {

// Linear sample of a track (nComp floats per time) at absolute time `t`.
// Out-of-range times clamp to the first/last sample.
void
sampleTrack(const std::vector<double>& times, const std::vector<float>& values,
            int nComp, double t, float* out)
{
    const std::size_t n = times.size();
    if (n == 0 || nComp <= 0 ||
        values.size() < n * (std::size_t)nComp) {
        return;
    }
    const std::size_t stride = (std::size_t)nComp;
    if (t <= times.front()) {
        std::memcpy(out, &values[0], sizeof(float) * stride);
        return;
    }
    if (t >= times.back()) {
        std::memcpy(out, &values[(n - 1) * stride], sizeof(float) * stride);
        return;
    }
    std::size_t hi = 1;
    while (hi < n && times[hi] < t) ++hi;
    if (hi >= n) {
        std::memcpy(out, &values[(n - 1) * stride], sizeof(float) * stride);
        return;
    }
    const std::size_t lo = hi - 1;
    const double span = times[hi] - times[lo];
    const float a = (span > 1e-12) ? (float)((t - times[lo]) / span) : 0.0f;
    const float* v0 = &values[lo * stride];
    const float* v1 = &values[hi * stride];
    for (int c = 0; c < nComp; ++c) {
        out[c] = v0[c] + (v1[c] - v0[c]) * a;
    }
}

} // namespace

bool
evaluateUsdNeutralArchiveFrame(const GeoArchiveResult& data, double srcTime,
                               GeoArchiveFrameEval& out, std::string& /*err*/,
                               const GeoArchiveMorphOverride* /*morphOverride*/)
{
    const double target = data.animTimeBegin + srcTime;

    out.nodeLocals.assign(data.nodes.size() * 16, 0.0f);
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        float* local = &out.nodeLocals[i * 16];
        const bool animated = !nd.animTimes.empty() &&
            nd.animMatrices.size() == nd.animTimes.size() * 16;
        if (animated) {
            sampleTrack(nd.animTimes, nd.animMatrices, 16, target, local);
        } else {
            std::memcpy(local, nd.localMatrix, 16 * sizeof(float));
        }
    }

    out.deformed.resize(data.meshes.size());
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        const GeoArchiveMeshData& md = data.meshes[m];
        if (!md.mesh) {
            out.deformed[m] = MeshDataPtr();
            continue;
        }
        const std::size_t nv = md.mesh->numVertices;
        const bool animated = !md.animTimes.empty() && nv > 0 &&
            md.animPoints.size() == md.animTimes.size() * nv * 3;
        if (!animated) {
            out.deformed[m] = md.mesh;
            continue;
        }
        // Fast path: copy the rest mesh and replace only the vertices -
        // topology, per-corner UVs, vertex colors and edge indices stay valid.
        MeshDataPtr dm(new MeshData(*md.mesh));
        dm->vertices.resize(nv * 3);
        sampleTrack(md.animTimes, md.animPoints, (int)(nv * 3), target,
                    dm->vertices.data());
        bumpMeshVersion(*dm);
        out.deformed[m] = dm;
    }
    return true;
}

NATRON_NAMESPACE_EXIT
