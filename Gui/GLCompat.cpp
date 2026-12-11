/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>.
 *
 * Fixed-function compatibility layer on top of OpenGL 4.1 core.
 * See Gui/GLCompat.h for the rationale.
 * ***** END LICENSE BLOCK ***** */

#define NATRON_GUI_GLCOMPAT_NO_MACROS
#include "Gui/GLCompat.h"
#include <QOpenGLContext>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <vector>

namespace Natron {
namespace GLCompat {
namespace {

// --------------------------------------------------------------------------
// 4x4 matrices, column-major (same layout as GL)
// --------------------------------------------------------------------------
struct Mat4 {
    GLfloat m[16];
};

void
setIdentity(Mat4& a)
{
    std::memset(a.m, 0, sizeof(a.m));
    a.m[0] = a.m[5] = a.m[10] = a.m[15] = 1.0f;
}

Mat4
multiply(const Mat4& a, const Mat4& b)
{
    Mat4 r;
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            GLfloat s = 0.0f;
            for (int k = 0; k < 4; ++k) {
                s += a.m[k * 4 + row] * b.m[c * 4 + k];
            }
            r.m[c * 4 + row] = s;
        }
    }
    return r;
}

void
makeTranslation(Mat4& r, GLfloat x, GLfloat y, GLfloat z)
{
    setIdentity(r);
    r.m[12] = x;
    r.m[13] = y;
    r.m[14] = z;
}

void
makeScale(Mat4& r, GLfloat x, GLfloat y, GLfloat z)
{
    setIdentity(r);
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
}

void
makeRotation(Mat4& r, GLfloat angleDeg, GLfloat x, GLfloat y, GLfloat z)
{
    GLfloat len = std::sqrt(x * x + y * y + z * z);
    if (len < 1e-8f) {
        setIdentity(r);
        return;
    }
    x /= len;
    y /= len;
    z /= len;
    const GLfloat a = angleDeg * (GLfloat)(3.14159265358979323846 / 180.0);
    const GLfloat c = std::cos(a);
    const GLfloat s = std::sin(a);
    const GLfloat t = 1.0f - c;
    setIdentity(r);
    r.m[0]  = t * x * x + c;
    r.m[1]  = t * x * y + s * z;
    r.m[2]  = t * x * z - s * y;
    r.m[4]  = t * x * y - s * z;
    r.m[5]  = t * y * y + c;
    r.m[6]  = t * y * z + s * x;
    r.m[8]  = t * x * z + s * y;
    r.m[9]  = t * y * z - s * x;
    r.m[10] = t * z * z + c;
}

void
normalMatrix3(const Mat4& mv, GLfloat out[9])
{
    // inverse-transpose of the upper-left 3x3
    const GLfloat a00 = mv.m[0], a01 = mv.m[4], a02 = mv.m[8];
    const GLfloat a10 = mv.m[1], a11 = mv.m[5], a12 = mv.m[9];
    const GLfloat a20 = mv.m[2], a21 = mv.m[6], a22 = mv.m[10];
    const GLfloat det = a00 * (a11 * a22 - a12 * a21)
                      - a01 * (a10 * a22 - a12 * a20)
                      + a02 * (a10 * a21 - a11 * a20);
    if (std::fabs(det) < 1e-12f) {
        out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f;
        out[3] = 0.0f; out[4] = 1.0f; out[5] = 0.0f;
        out[6] = 0.0f; out[7] = 0.0f; out[8] = 1.0f;
        return;
    }
    const GLfloat inv = 1.0f / det;
    const GLfloat i00 =  (a11 * a22 - a12 * a21) * inv;
    const GLfloat i01 = -(a01 * a22 - a02 * a21) * inv;
    const GLfloat i02 =  (a01 * a12 - a02 * a11) * inv;
    const GLfloat i10 = -(a10 * a22 - a12 * a20) * inv;
    const GLfloat i11 =  (a00 * a22 - a02 * a20) * inv;
    const GLfloat i12 = -(a00 * a12 - a02 * a10) * inv;
    const GLfloat i20 =  (a10 * a21 - a11 * a20) * inv;
    const GLfloat i21 = -(a00 * a21 - a01 * a20) * inv;
    const GLfloat i22 =  (a00 * a11 - a01 * a10) * inv;
    // transpose
    out[0] = i00; out[1] = i10; out[2] = i20;
    out[3] = i01; out[4] = i11; out[5] = i21;
    out[6] = i02; out[7] = i12; out[8] = i22;
}

// --------------------------------------------------------------------------
// Client-array / state tracking
// --------------------------------------------------------------------------
struct ClientArray {
    bool enabled;
    GLint size;
    GLenum type;
    GLsizei stride;
    const void* ptr;
    GLuint vbo;   // GL_ARRAY_BUFFER binding when the pointer was set (0 = client memory)

    ClientArray()
        : enabled(false), size(0), type(GL_FLOAT), stride(0), ptr(0), vbo(0)
    {}
};

struct Vertex {
    GLfloat pos[3];
    GLfloat col[4];
    GLfloat uv[2];
};

struct State {
    Mat4 projection;
    Mat4 modelview;
    std::vector<Mat4> projStack;
    std::vector<Mat4> mvStack;
    GLenum matrixMode;

    GLfloat color[4];
    GLfloat texCoord[2];
    GLfloat normal[3];

    bool texture2D;
    bool alphaTest;
    GLenum alphaFunc;
    GLfloat alphaRef;
    bool lineStipple;
    GLint stippleFactor;
    GLushort stipplePattern;

    ClientArray vtx;
    ClientArray col;
    ClientArray uv;
    ClientArray nrm;

    GLuint arrayBuffer;
    GLuint elementBuffer;

    bool inBegin;
    GLenum beginMode;
    std::vector<Vertex> verts;

    State()
        : matrixMode(GL_MODELVIEW)
        , texture2D(false)
        , alphaTest(false)
        , alphaFunc(GL_ALWAYS)
        , alphaRef(0.0f)
        , lineStipple(false)
        , stippleFactor(1)
        , stipplePattern(0xFFFF)
        , arrayBuffer(0)
        , elementBuffer(0)
        , inBegin(false)
        , beginMode(GL_POINTS)
    {
        setIdentity(projection);
        setIdentity(modelview);
        color[0] = color[1] = color[2] = color[3] = 1.0f;
        texCoord[0] = texCoord[1] = 0.0f;
        normal[0] = normal[1] = 0.0f;
        normal[2] = 1.0f;
    }
};

struct ExtraAttrib {
    bool enabled;
    GLint size;
    GLenum type;
    GLboolean normalized;
    GLsizei stride;
    const void* ptr;
    GLuint vbo;

    ExtraAttrib()
        : enabled(false), size(0), type(GL_FLOAT), normalized(GL_FALSE)
        , stride(0), ptr(0), vbo(0)
    {}
};

// Every GL object and the fixed-function state belong to one OpenGL context.
// Viewport3D widgets do NOT share contexts on macOS (Qt falls back to an
// unshared context when formats differ), so keeping these in globals made the
// second viewport reuse handles created in the first context and render black.
struct Ctx {
    State state;
    std::vector<State> attribStack;
    std::map<GLuint, ExtraAttrib> extra;
    GLuint program;
    GLuint vao;
    GLuint immVbo;
    GLuint tempVbo[4];
    GLuint tempEbo;
    GLint locMvp, locUseTex, locAlphaTest, locAlphaFunc, locAlphaRef;
    GLint locStipple, locStippleFactor, locStipplePattern, locTex;

    Ctx()
        : program(0), vao(0), immVbo(0), tempEbo(0)
        , locMvp(-1), locUseTex(-1), locAlphaTest(-1), locAlphaFunc(-1), locAlphaRef(-1)
        , locStipple(-1), locStippleFactor(-1), locStipplePattern(-1), locTex(-1)
    {
        tempVbo[0] = tempVbo[1] = tempVbo[2] = tempVbo[3] = 0;
    }
};

std::map<QOpenGLContext*, Ctx*> g_contexts;

Ctx&
ctx()
{
    QOpenGLContext* c = QOpenGLContext::currentContext();
    Ctx*& p = g_contexts[c];
    if (!p) {
        p = new Ctx();
    }
    return *p;
}

namespace {

// GLProtectMatrix(GL_PROJECTION) / (GL_MODELVIEW) must move the emulation's
// own stack, not just the driver's (see Global/GLCompatHooks.h).
void
protectMatrixPush(GLenum mode)
{
    if (mode == GL_PROJECTION) {
        ctx().state.projStack.push_back(ctx().state.projection);
    } else {
        ctx().state.mvStack.push_back(ctx().state.modelview);
    }
}

void
protectMatrixPop(GLenum mode)
{
    if (mode == GL_PROJECTION) {
        if (!ctx().state.projStack.empty()) {
            ctx().state.projection = ctx().state.projStack.back();
            ctx().state.projStack.pop_back();
        }
    } else {
        if (!ctx().state.mvStack.empty()) {
            ctx().state.modelview = ctx().state.mvStack.back();
            ctx().state.mvStack.pop_back();
        }
    }
}

// Installed at load time so that even the first GLProtectAttrib/GLProtectMatrix
// scope in a process is mirrored into the emulation.
struct ProtectHooksInstaller
{
    ProtectHooksInstaller()
    {
        glCompatAttribPush = &pushAttrib;
        glCompatAttribPop = &popAttrib;
        glCompatMatrixPush = &protectMatrixPush;
        glCompatMatrixPop = &protectMatrixPop;
    }
};

ProtectHooksInstaller gProtectHooksInstaller;

} // anonymous namespace

// --------------------------------------------------------------------------
// Shaders
// --------------------------------------------------------------------------
const char* kCompatVS =
    "#version 410 core\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec4 aColor;\n"
    "layout(location = 2) in vec2 aUV;\n"
    "uniform mat4 u_mvp;\n"
    "out vec4 vColor;\n"
    "out vec2 vUV;\n"
    "void main() {\n"
    "    gl_Position = u_mvp * vec4(aPos, 1.0);\n"
    "    vColor = aColor;\n"
    "    vUV = aUV;\n"
    "}\n";

const char* kCompatFS =
    "#version 410 core\n"
    "in vec4 vColor;\n"
    "in vec2 vUV;\n"
    "uniform sampler2D u_tex;\n"
    "uniform int u_useTex;\n"
    "uniform int u_alphaTest;\n"
    "uniform int u_alphaFunc;\n"
    "uniform float u_alphaRef;\n"
    "uniform int u_stipple;\n"
    "uniform int u_stippleFactor;\n"
    "uniform int u_stipplePattern;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec4 c = vColor;\n"
    "    if (u_useTex != 0) c *= texture(u_tex, vUV);\n"
    "    if (u_alphaTest != 0) {\n"
    "        bool pass = true;\n"
    "        if (u_alphaFunc == 0x0200) pass = false;\n"
    "        else if (u_alphaFunc == 0x0201) pass = (c.a <  u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0202) pass = (c.a == u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0203) pass = (c.a <= u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0204) pass = (c.a >  u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0205) pass = (c.a != u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0206) pass = (c.a >= u_alphaRef);\n"
    "        else if (u_alphaFunc == 0x0207) pass = true;\n"
    "        if (!pass) discard;\n"
    "    }\n"
    "    if (u_stipple != 0) {\n"
    "        int f = max(u_stippleFactor, 1);\n"
    "        int bit = (int(gl_FragCoord.x) + int(gl_FragCoord.y)) / f;\n"
    "        if (((u_stipplePattern >> (bit & 15)) & 1) == 0) discard;\n"
    "    }\n"
    "    fragColor = c;\n"
    "}\n";

GLuint
compileShader(GLenum stage, const char* src, const char* name)
{
    GLuint sh = glCreateShader(stage);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = { 0 };
        GLsizei n = 0;
        glGetShaderInfoLog(sh, (GLsizei)sizeof(log) - 1, &n, log);
        std::fprintf(stderr, "[GLCompat] %s compile failed:\n%s\n", name, log);
        std::fflush(stderr);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint
ensureProgram()
{
    if (ctx().program) {
        return ctx().program;
    }
    GLuint vs = compileShader(GL_VERTEX_SHADER, kCompatVS, "compat vertex");
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kCompatFS, "compat fragment");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    ctx().program = glCreateProgram();
    glAttachShader(ctx().program, vs);
    glAttachShader(ctx().program, fs);
    glLinkProgram(ctx().program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(ctx().program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = { 0 };
        GLsizei n = 0;
        glGetProgramInfoLog(ctx().program, (GLsizei)sizeof(log) - 1, &n, log);
        std::fprintf(stderr, "[GLCompat] program link failed:\n%s\n", log);
        std::fflush(stderr);
        glDeleteProgram(ctx().program);
        ctx().program = 0;
        return 0;
    }
    ctx().locMvp = glGetUniformLocation(ctx().program, "u_mvp");
    ctx().locUseTex = glGetUniformLocation(ctx().program, "u_useTex");
    ctx().locAlphaTest = glGetUniformLocation(ctx().program, "u_alphaTest");
    ctx().locAlphaFunc = glGetUniformLocation(ctx().program, "u_alphaFunc");
    ctx().locAlphaRef = glGetUniformLocation(ctx().program, "u_alphaRef");
    ctx().locStipple = glGetUniformLocation(ctx().program, "u_stipple");
    ctx().locStippleFactor = glGetUniformLocation(ctx().program, "u_stippleFactor");
    ctx().locStipplePattern = glGetUniformLocation(ctx().program, "u_stipplePattern");
    ctx().locTex = glGetUniformLocation(ctx().program, "u_tex");
    glUseProgram(ctx().program);
    if (ctx().locTex >= 0) {
        glUniform1i(ctx().locTex, 0);
    }
    glUseProgram(0);
    if (!ctx().vao) {
        glGenVertexArrays(1, &ctx().vao);
    }
    return ctx().program;
}

void
ensureVao()
{
    if (!ctx().vao) {
        glGenVertexArrays(1, &ctx().vao);
    }
}

void
setMatrixUniforms(GLuint prog)
{
    if (!prog) {
        return;
    }
    GLint locMvp = glGetUniformLocation(prog, "u_mvp");
    if (locMvp >= 0) {
        Mat4 mvp = multiply(ctx().state.projection, ctx().state.modelview);
        glUniformMatrix4fv(locMvp, 1, GL_FALSE, mvp.m);
    }
    GLint locN = glGetUniformLocation(prog, "u_normalMatrix");
    if (locN >= 0) {
        GLfloat n[9];
        normalMatrix3(ctx().state.modelview, n);
        glUniformMatrix3fv(locN, 1, GL_FALSE, n);
    }
}

GLsizei
typeSize(GLenum t)
{
    switch (t) {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE: return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
        case GL_HALF_FLOAT: return 2;
        case GL_INT:
        case GL_UNSIGNED_INT:
        case GL_FLOAT: return 4;
        case GL_DOUBLE: return 8;
        default: return 4;
    }
}

size_t
maxIndexValue(const void* indices, GLenum type, GLsizei count)
{
    size_t mx = 0;
    if (!indices || count <= 0) {
        return 0;
    }
    if (type == GL_UNSIGNED_INT) {
        const GLuint* p = (const GLuint*)indices;
        for (GLsizei i = 0; i < count; ++i) {
            if ((size_t)p[i] > mx) mx = p[i];
        }
    } else if (type == GL_UNSIGNED_SHORT) {
        const GLushort* p = (const GLushort*)indices;
        for (GLsizei i = 0; i < count; ++i) {
            if ((size_t)p[i] > mx) mx = p[i];
        }
    } else if (type == GL_UNSIGNED_BYTE) {
        const GLubyte* p = (const GLubyte*)indices;
        for (GLsizei i = 0; i < count; ++i) {
            if ((size_t)p[i] > mx) mx = p[i];
        }
    }
    return mx;
}

void
bindClientArray(GLuint loc,
                const ClientArray& a,
                bool normalized,
                GLint first,
                GLsizei count,
                bool indexed,
                const void* indices,
                GLenum indexType,
                GLsizei indexCount)
{
    if (!a.enabled) {
        return;
    }
    GLsizei stride = a.stride;
    if (stride == 0) {
        stride = (GLsizei)a.size * typeSize(a.type);
    }
    GLuint vbo = a.vbo;
    const void* offset = a.ptr;

    if (vbo == 0) {
        size_t bytes;
        if (indexed) {
            bytes = (maxIndexValue(indices, indexType, indexCount) + 1) * (size_t)stride;
        } else {
            bytes = (size_t)(first + count) * (size_t)stride;
        }
        if (bytes == 0) {
            bytes = 1;
        }
        if (!ctx().tempVbo[loc]) {
            glGenBuffers(1, &ctx().tempVbo[loc]);
        }
        glBindBuffer(GL_ARRAY_BUFFER, ctx().tempVbo[loc]);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, a.ptr, GL_STREAM_DRAW);
        vbo = ctx().tempVbo[loc];
        offset = (const void*)((size_t)0 + (indexed ? 0 : (size_t)first * (size_t)stride));
    } else if (!indexed && first > 0) {
        offset = (const void*)((const char*)a.ptr + (size_t)first * (size_t)stride);
    }

    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glVertexAttribPointer(loc, a.size, a.type, normalized ? GL_TRUE : GL_FALSE, stride, offset);
    glEnableVertexAttribArray(loc);
}

void
applyExtras()
{
    for (std::map<GLuint, ExtraAttrib>::const_iterator it = ctx().extra.begin(); it != ctx().extra.end(); ++it) {
        const ExtraAttrib& e = it->second;
        if (!e.enabled) {
            continue;
        }
        if (e.vbo) {
            glBindBuffer(GL_ARRAY_BUFFER, e.vbo);
        }
        glVertexAttribPointer(it->first, e.size, e.type, e.normalized, e.stride, e.ptr);
        glEnableVertexAttribArray(it->first);
    }
}

void
disableExtras()
{
    for (std::map<GLuint, ExtraAttrib>::const_iterator it = ctx().extra.begin(); it != ctx().extra.end(); ++it) {
        if (it->second.enabled) {
            glDisableVertexAttribArray(it->first);
        }
    }
}

void
drawImpl(GLenum mode,
         GLint first,
         GLsizei count,
         bool indexed,
         GLenum indexType,
         const void* indices,
         GLsizei indexCount)
{
    const bool hasLegacy = ctx().state.vtx.enabled || ctx().state.col.enabled
                        || ctx().state.uv.enabled || ctx().state.nrm.enabled;

    if (std::getenv("NATRON_DEBUG_GLCOMPAT")) {
        GLint cp = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &cp);
        std::fprintf(stderr, "[GLCOMPAT] mode=0x%x first=%d count=%d indexed=%d vtx=%d col=%d uv=%d nrm=%d ebo=%u prog=%d tex2d=%d uvVbo=%u\n",
                     (unsigned)mode, (int)first, (int)count, (int)indexed,
                     (int)ctx().state.vtx.enabled, (int)ctx().state.col.enabled,
                     (int)ctx().state.uv.enabled, (int)ctx().state.nrm.enabled,
                     (unsigned)ctx().state.elementBuffer, (int)cp,
                     (int)ctx().state.texture2D, (unsigned)ctx().state.uv.vbo);
        std::fflush(stderr);
    }

    if (!hasLegacy && ctx().extra.empty()) {
        if (indexed) {
            glDrawElements(mode, count, indexType, indices);
        } else {
            glDrawArrays(mode, first, count);
        }
        return;
    }

    GLint prevProg = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    GLuint prog = (GLuint)prevProg;
    bool usingCompat = false;
    if (prog == 0) {
        prog = ensureProgram();
        if (!prog) {
            return;
        }
        glUseProgram(prog);
        usingCompat = true;
    }
    ensureVao();
    glBindVertexArray(ctx().vao);

    setMatrixUniforms(prog);

    if (usingCompat) {
        glActiveTexture(GL_TEXTURE0);
        GLint tex = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex);
        glUniform1i(ctx().locUseTex, ctx().state.texture2D ? 1 : 0);
        glUniform1i(ctx().locAlphaTest, ctx().state.alphaTest ? 1 : 0);
        glUniform1i(ctx().locAlphaFunc, (GLint)ctx().state.alphaFunc);
        glUniform1f(ctx().locAlphaRef, ctx().state.alphaRef);
        glUniform1i(ctx().locStipple, ctx().state.lineStipple ? 1 : 0);
        glUniform1i(ctx().locStippleFactor, ctx().state.stippleFactor);
        glUniform1i(ctx().locStipplePattern, (GLint)ctx().state.stipplePattern);
    }

    bindClientArray(0, ctx().state.vtx, false, first, count, indexed, indices, indexType, indexCount);
    bindClientArray(1, ctx().state.col, ctx().state.col.type == GL_UNSIGNED_BYTE, first, count, indexed, indices, indexType, indexCount);
    bindClientArray(2, ctx().state.uv, false, first, count, indexed, indices, indexType, indexCount);
    bindClientArray(3, ctx().state.nrm, ctx().state.nrm.type == GL_BYTE, first, count, indexed, indices, indexType, indexCount);

    if (!ctx().state.vtx.enabled) {
        glDisableVertexAttribArray(0);
        glVertexAttrib3f(0, 0.0f, 0.0f, 0.0f);
    }
    if (!ctx().state.col.enabled) {
        glDisableVertexAttribArray(1);
        glVertexAttrib4f(1, ctx().state.color[0], ctx().state.color[1], ctx().state.color[2], 1.0f);
    }
    if (!ctx().state.uv.enabled) {
        glDisableVertexAttribArray(2);
        glVertexAttrib2f(2, 0.0f, 0.0f);
    }
    if (!ctx().state.nrm.enabled) {
        glDisableVertexAttribArray(3);
        glVertexAttrib3f(3, 0.0f, 0.0f, 1.0f);
    }

    applyExtras();

    if (indexed) {
        if (ctx().state.elementBuffer) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx().state.elementBuffer);
            glDrawElements(mode, count, indexType, indices);
        } else {
            const GLsizeiptr bytes = (GLsizeiptr)count * (GLsizeiptr)typeSize(indexType);
            if (!ctx().tempEbo) {
                glGenBuffers(1, &ctx().tempEbo);
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ctx().tempEbo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, bytes, indices, GL_STREAM_DRAW);
            glDrawElements(mode, count, indexType, 0);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        }
    } else {
        glDrawArrays(mode, first, count);
    }

    for (GLuint i = 0; i < 4; ++i) {
        glDisableVertexAttribArray(i);
    }
    disableExtras();
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, ctx().state.arrayBuffer);
    if (usingCompat) {
        glUseProgram((GLuint)prevProg);
    }
}

} // anonymous namespace

// --------------------------------------------------------------------------
// Public API
// --------------------------------------------------------------------------
void
reset()
{
    if (ctx().program) {
        glDeleteProgram(ctx().program);
        ctx().program = 0;
    }
    if (ctx().vao) {
        glDeleteVertexArrays(1, &ctx().vao);
        ctx().vao = 0;
    }
    if (ctx().immVbo) {
        glDeleteBuffers(1, &ctx().immVbo);
        ctx().immVbo = 0;
    }
    for (int i = 0; i < 4; ++i) {
        if (ctx().tempVbo[i]) {
            glDeleteBuffers(1, &ctx().tempVbo[i]);
            ctx().tempVbo[i] = 0;
        }
    }
    if (ctx().tempEbo) {
        glDeleteBuffers(1, &ctx().tempEbo);
        ctx().tempEbo = 0;
    }
    ctx().state = State();
    ctx().attribStack.clear();
    ctx().extra.clear();
    ctx().locMvp = ctx().locUseTex = ctx().locAlphaTest = ctx().locAlphaFunc = -1;
    ctx().locAlphaRef = ctx().locStipple = ctx().locStippleFactor = ctx().locStipplePattern = ctx().locTex = -1;
}

void
begin(GLenum mode)
{
    ctx().state.inBegin = true;
    ctx().state.beginMode = mode;
    ctx().state.verts.clear();
}

void
end()
{
    if (!ctx().state.inBegin) {
        return;
    }
    ctx().state.inBegin = false;
    if (getenv("NATRON_VR_DEBUG")) {
        std::fprintf(stderr, "[GC] end mode=0x%x verts=%d\n", (unsigned)ctx().state.beginMode,
                     (int)ctx().state.verts.size());
        std::fflush(stderr);
    }
    if (ctx().state.verts.empty()) {
        return;
    }

    GLint prevProg = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    GLuint prog = (GLuint)prevProg;
    bool usingCompat = false;
    if (prog == 0) {
        prog = ensureProgram();
        if (!prog) {
            ctx().state.verts.clear();
            return;
        }
        glUseProgram(prog);
        usingCompat = true;
    }
    ensureVao();
    glBindVertexArray(ctx().vao);
    setMatrixUniforms(prog);

    glActiveTexture(GL_TEXTURE0);
    GLint tex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex);
    if (usingCompat) {
        glUniform1i(ctx().locUseTex, ctx().state.texture2D ? 1 : 0);
        glUniform1i(ctx().locAlphaTest, ctx().state.alphaTest ? 1 : 0);
        glUniform1i(ctx().locAlphaFunc, (GLint)ctx().state.alphaFunc);
        glUniform1f(ctx().locAlphaRef, ctx().state.alphaRef);
        glUniform1i(ctx().locStipple, ctx().state.lineStipple ? 1 : 0);
        glUniform1i(ctx().locStippleFactor, ctx().state.stippleFactor);
        glUniform1i(ctx().locStipplePattern, (GLint)ctx().state.stipplePattern);
    }

    if (!ctx().immVbo) {
        glGenBuffers(1, &ctx().immVbo);
    }
    glBindBuffer(GL_ARRAY_BUFFER, ctx().immVbo);

    const GLsizei stride = (GLsizei)sizeof(Vertex);
    GLenum mode = ctx().state.beginMode;

    std::vector<Vertex> tri;
    const Vertex* data = NULL;
    GLsizei count = 0;
    GLenum drawMode = mode;

    if (mode == GL_QUADS) {
        tri.reserve((ctx().state.verts.size() / 4) * 6);
        for (size_t i = 0; i + 3 < ctx().state.verts.size(); i += 4) {
            tri.push_back(ctx().state.verts[i + 0]);
            tri.push_back(ctx().state.verts[i + 1]);
            tri.push_back(ctx().state.verts[i + 2]);
            tri.push_back(ctx().state.verts[i + 0]);
            tri.push_back(ctx().state.verts[i + 2]);
            tri.push_back(ctx().state.verts[i + 3]);
        }
        data = tri.empty() ? NULL : &tri[0];
        count = (GLsizei)tri.size();
        drawMode = GL_TRIANGLES;
    } else if (mode == GL_POLYGON) {
        // Not a core primitive; the 2D viewer uses it for the image/checker quads.
        data = &ctx().state.verts[0];
        count = (GLsizei)ctx().state.verts.size();
        drawMode = GL_TRIANGLE_FAN;
    } else {
        data = &ctx().state.verts[0];
        count = (GLsizei)ctx().state.verts.size();
    }

    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(Vertex)), data, GL_STREAM_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (const void*)offsetof(Vertex, pos));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, (const void*)offsetof(Vertex, col));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (const void*)offsetof(Vertex, uv));
    glEnableVertexAttribArray(2);
    glDisableVertexAttribArray(3);
    glVertexAttrib3f(3, 0.0f, 0.0f, 1.0f);
    glDrawArrays(drawMode, 0, count);

    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, ctx().state.arrayBuffer);
    if (usingCompat) {
        glUseProgram((GLuint)prevProg);
    }
    ctx().state.verts.clear();
}

void
vertex2f(GLfloat x, GLfloat y)
{
    vertex3f(x, y, 0.0f);
}

void
vertex3f(GLfloat x, GLfloat y, GLfloat z)
{
    Vertex v;
    v.pos[0] = x; v.pos[1] = y; v.pos[2] = z;
    std::memcpy(v.col, ctx().state.color, sizeof(v.col));
    v.uv[0] = ctx().state.texCoord[0];
    v.uv[1] = ctx().state.texCoord[1];
    ctx().state.verts.push_back(v);
}

void
vertex3d(GLdouble x, GLdouble y, GLdouble z)
{
    vertex3f((GLfloat)x, (GLfloat)y, (GLfloat)z);
}

void
vertex3fv(const GLfloat* v)
{
    if (v) {
        vertex3f(v[0], v[1], v[2]);
    }
}

void
color3f(GLfloat r, GLfloat g, GLfloat b)
{
    ctx().state.color[0] = r;
    ctx().state.color[1] = g;
    ctx().state.color[2] = b;
    ctx().state.color[3] = 1.0f;
}

void
color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    ctx().state.color[0] = r;
    ctx().state.color[1] = g;
    ctx().state.color[2] = b;
    ctx().state.color[3] = a;
}

void
texCoord2f(GLfloat s, GLfloat t)
{
    ctx().state.texCoord[0] = s;
    ctx().state.texCoord[1] = t;
}

void
texCoord4f(GLfloat s, GLfloat t, GLfloat /*r*/, GLfloat q)
{
    if (std::fabs(q) > 1e-8f && q != 1.0f) {
        ctx().state.texCoord[0] = s / q;
        ctx().state.texCoord[1] = t / q;
    } else {
        ctx().state.texCoord[0] = s;
        ctx().state.texCoord[1] = t;
    }
}

void
normal3f(GLfloat /*x*/, GLfloat /*y*/, GLfloat /*z*/)
{
}

void
matrixMode(GLenum mode)
{
    ctx().state.matrixMode = mode;
}

void
loadIdentity()
{
    Mat4& m = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    setIdentity(m);
}

void
loadMatrixf(const GLfloat* m)
{
    if (!m) {
        return;
    }
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    std::memcpy(dst.m, m, sizeof(dst.m));
}

void
multMatrixf(const GLfloat* m)
{
    if (!m) {
        return;
    }
    Mat4 tmp;
    std::memcpy(tmp.m, m, sizeof(tmp.m));
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, tmp);
}

void
pushMatrix()
{
    if (ctx().state.matrixMode == GL_PROJECTION) {
        ctx().state.projStack.push_back(ctx().state.projection);
    } else {
        ctx().state.mvStack.push_back(ctx().state.modelview);
    }
}

void
popMatrix()
{
    if (ctx().state.matrixMode == GL_PROJECTION) {
        if (!ctx().state.projStack.empty()) {
            ctx().state.projection = ctx().state.projStack.back();
            ctx().state.projStack.pop_back();
        }
    } else {
        if (!ctx().state.mvStack.empty()) {
            ctx().state.modelview = ctx().state.mvStack.back();
            ctx().state.mvStack.pop_back();
        }
    }
}

void
translatef(GLfloat x, GLfloat y, GLfloat z)
{
    Mat4 t;
    makeTranslation(t, x, y, z);
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, t);
}

void
rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    Mat4 r;
    makeRotation(r, angle, x, y, z);
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, r);
}

void
scalef(GLfloat x, GLfloat y, GLfloat z)
{
    Mat4 s;
    makeScale(s, x, y, z);
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, s);
}

void
ortho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
      GLdouble nearVal, GLdouble farVal)
{
    Mat4 o;
    setIdentity(o);
    o.m[0] = (GLfloat)(2.0 / (right - left));
    o.m[5] = (GLfloat)(2.0 / (top - bottom));
    o.m[10] = (GLfloat)(-2.0 / (farVal - nearVal));
    o.m[12] = (GLfloat)(-(right + left) / (right - left));
    o.m[13] = (GLfloat)(-(top + bottom) / (top - bottom));
    o.m[14] = (GLfloat)(-(farVal + nearVal) / (farVal - nearVal));
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, o);
}

void
frustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
        GLdouble nearVal, GLdouble farVal)
{
    Mat4 f;
    setIdentity(f);
    f.m[0] = (GLfloat)(2.0 * nearVal / (right - left));
    f.m[5] = (GLfloat)(2.0 * nearVal / (top - bottom));
    f.m[8] = (GLfloat)((right + left) / (right - left));
    f.m[9] = (GLfloat)((top + bottom) / (top - bottom));
    f.m[10] = (GLfloat)(-(farVal + nearVal) / (farVal - nearVal));
    f.m[11] = -1.0f;
    f.m[14] = (GLfloat)(-(2.0 * farVal * nearVal) / (farVal - nearVal));
    f.m[15] = 0.0f;
    Mat4& dst = (ctx().state.matrixMode == GL_PROJECTION) ? ctx().state.projection : ctx().state.modelview;
    dst = multiply(dst, f);
}

void
getFloatv(GLenum pname, GLfloat* out)
{
    if (!out) {
        return;
    }
    if (pname == GL_MODELVIEW_MATRIX) {
        std::memcpy(out, ctx().state.modelview.m, sizeof(ctx().state.modelview.m));
        return;
    }
    if (pname == GL_PROJECTION_MATRIX) {
        std::memcpy(out, ctx().state.projection.m, sizeof(ctx().state.projection.m));
        return;
    }
    if (pname == GL_TEXTURE_MATRIX) {
        std::memcpy(out, ctx().state.modelview.m, sizeof(ctx().state.modelview.m));
        return;
    }
    ::glGetFloatv(pname, out);
}

void
getMatrices(GLfloat* projection, GLfloat* modelview)
{
    State& s = ctx().state;
    if (projection) {
        std::memcpy(projection, s.projection.m, sizeof(s.projection.m));
    }
    if (modelview) {
        std::memcpy(modelview, s.modelview.m, sizeof(s.modelview.m));
    }
}

void
getDoublev(GLenum pname, GLdouble* out)
{
    if (!out) {
        return;
    }
    const Mat4* m = 0;
    if (pname == GL_MODELVIEW_MATRIX) {
        m = &ctx().state.modelview;
    } else if (pname == GL_PROJECTION_MATRIX) {
        m = &ctx().state.projection;
    } else if (pname == GL_TEXTURE_MATRIX) {
        m = &ctx().state.modelview;
    }
    if (m) {
        for (int i = 0; i < 16; ++i) {
            out[i] = (GLdouble)m->m[i];
        }
        return;
    }
    ::glGetDoublev(pname, out);
}

void
enable(GLenum cap)
{
    switch (cap) {
        case GL_TEXTURE_2D:      ctx().state.texture2D = true; return;
        case GL_ALPHA_TEST:      ctx().state.alphaTest = true; return;
        case GL_LINE_STIPPLE:    ctx().state.lineStipple = true; return;
        case GL_LIGHTING:
        case GL_POINT_SMOOTH:
        case GL_LINE_SMOOTH:
        case GL_COLOR_MATERIAL:
        case GL_NORMALIZE:
            return; // no fixed-function lighting / smoothing in core
        case GL_POINT_SPRITE:
            // Not fixed-function decoration: in a compatibility context this is
            // what defines gl_PointCoord. The particle/splat preview shaders
            // sample it to cut their soft disc and discard the corners, so
            // swallowing the enable made every fragment discard - the preview
            // points were invisible (reported as "black"). A core profile always
            // defines gl_PointCoord, and has no such enum to enable.
#if defined(__APPLE__)
            return;
#else
            ::glEnable(cap);
            return;
#endif
        default:
            break;
    }
    ::glEnable(cap);
}

void
disable(GLenum cap)
{
    switch (cap) {
        case GL_TEXTURE_2D:      ctx().state.texture2D = false; return;
        case GL_ALPHA_TEST:      ctx().state.alphaTest = false; return;
        case GL_LINE_STIPPLE:    ctx().state.lineStipple = false; return;
        case GL_LIGHTING:
        case GL_POINT_SMOOTH:
        case GL_LINE_SMOOTH:
        case GL_COLOR_MATERIAL:
        case GL_NORMALIZE:
            return;
        case GL_POINT_SPRITE:
#if defined(__APPLE__)
            return;
#else
            ::glDisable(cap);
            return;
#endif
        default:
            break;
    }
    ::glDisable(cap);
}

void
alphaFunc(GLenum func, GLclampf ref)
{
    ctx().state.alphaFunc = func;
    ctx().state.alphaRef = ref;
}

void
lineStipple(GLint factor, GLushort pattern)
{
    ctx().state.stippleFactor = (factor > 0) ? factor : 1;
    ctx().state.stipplePattern = pattern;
}

void
pushAttrib(GLbitfield /*mask*/)
{
    ctx().attribStack.push_back(ctx().state);
}

void
popAttrib()
{
    if (!ctx().attribStack.empty()) {
        ctx().state = ctx().attribStack.back();
        ctx().attribStack.pop_back();
    }
}

void
hint(GLenum /*target*/, GLenum /*mode*/)
{
    // Legacy hints (line/point smoothing, perspective correction) have no
    // equivalent in a core profile.
}

void
enableClientState(GLenum cap)
{
    switch (cap) {
        case GL_VERTEX_ARRAY:         ctx().state.vtx.enabled = true; return;
        case GL_COLOR_ARRAY:          ctx().state.col.enabled = true; return;
        case GL_TEXTURE_COORD_ARRAY:  ctx().state.uv.enabled = true; return;
        case GL_NORMAL_ARRAY:         ctx().state.nrm.enabled = true; return;
        default: return;
    }
}

void
disableClientState(GLenum cap)
{
    switch (cap) {
        case GL_VERTEX_ARRAY:         ctx().state.vtx.enabled = false; return;
        case GL_COLOR_ARRAY:          ctx().state.col.enabled = false; return;
        case GL_TEXTURE_COORD_ARRAY:  ctx().state.uv.enabled = false; return;
        case GL_NORMAL_ARRAY:         ctx().state.nrm.enabled = false; return;
        default: return;
    }
}

void
vertexPointer(GLint size, GLenum type, GLsizei stride, const void* ptr)
{
    ctx().state.vtx.size = size;
    ctx().state.vtx.type = type;
    ctx().state.vtx.stride = stride;
    ctx().state.vtx.ptr = ptr;
    ctx().state.vtx.vbo = ctx().state.arrayBuffer;
}

void
colorPointer(GLint size, GLenum type, GLsizei stride, const void* ptr)
{
    ctx().state.col.size = size;
    ctx().state.col.type = type;
    ctx().state.col.stride = stride;
    ctx().state.col.ptr = ptr;
    ctx().state.col.vbo = ctx().state.arrayBuffer;
}

void
texCoordPointer(GLint size, GLenum type, GLsizei stride, const void* ptr)
{
    ctx().state.uv.size = size;
    ctx().state.uv.type = type;
    ctx().state.uv.stride = stride;
    ctx().state.uv.ptr = ptr;
    ctx().state.uv.vbo = ctx().state.arrayBuffer;
}

void
normalPointer(GLenum type, GLsizei stride, const void* ptr)
{
    ctx().state.nrm.size = 3;
    ctx().state.nrm.type = type;
    ctx().state.nrm.stride = stride;
    ctx().state.nrm.ptr = ptr;
    ctx().state.nrm.vbo = ctx().state.arrayBuffer;
}

void
clientActiveTexture(GLenum /*tex*/)
{
}

void
bindBuffer(GLenum target, GLuint buffer)
{
    if (target == GL_ARRAY_BUFFER) {
        ctx().state.arrayBuffer = buffer;
    } else if (target == GL_ELEMENT_ARRAY_BUFFER) {
        ctx().state.elementBuffer = buffer;
    }
    ::glBindBuffer(target, buffer);
}

void
drawArrays(GLenum mode, GLint first, GLsizei count)
{
    drawImpl(mode, first, count, false, 0, 0, 0);
}

void
drawElements(GLenum mode, GLsizei count, GLenum type, const void* indices)
{
    drawImpl(mode, 0, count, true, type, indices, count);
}

void
enableVertexAttribArray(GLuint index)
{
    ExtraAttrib& e = ctx().extra[index];
    e.enabled = true;
}

void
disableVertexAttribArray(GLuint index)
{
    ExtraAttrib& e = ctx().extra[index];
    e.enabled = false;
}

void
vertexAttribPointer(GLuint index, GLint size, GLenum type,
                    GLboolean normalized, GLsizei stride, const void* ptr)
{
    ExtraAttrib& e = ctx().extra[index];
    e.size = size;
    e.type = type;
    e.normalized = normalized;
    e.stride = stride;
    e.ptr = ptr;
    e.vbo = ctx().state.arrayBuffer;
}

} // namespace GLCompat
} // namespace Natron

#if defined(__APPLE__)
// Stable C entry point: OFX plug-ins run in this process and seed their own
// core-profile compat layer with the host matrices before drawing an interact.
extern "C" __attribute__((visibility("default"))) void
NatronGLCompatGetMatrices(float* projection, float* modelview)
{
    Natron::GLCompat::getMatrices(projection, modelview);
}
#endif

