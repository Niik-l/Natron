/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>.
 *
 * Core-profile compatibility layer for the 3D viewport.
 *
 * The viewport was written against the OpenGL fixed-function pipeline
 * (glBegin/glVertex, glMatrixMode, client arrays, GL_TEXTURE_2D, ...), which
 * exists on Windows/Linux compatibility contexts but NOT on macOS, where the
 * highest available profile is 4.1 core.  This header maps that legacy API
 * onto a small shader-based implementation so Viewport3D.cpp can run unchanged
 * in a core context.
 *
 * Include this ONLY from a translation unit whose GL context is core profile
 * (currently Gui/Viewport3D.cpp).  It deliberately #defines the legacy GL
 * entry points so the existing call sites keep working.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_GLCOMPAT_H
#define NATRON_GUI_GLCOMPAT_H

#include "Global/GLIncludes.h"

namespace Natron {
namespace GLCompat {

// Call once at the start of initializeGL(): drops per-context objects (program,
// VAO, VBOs) and resets the matrix/state stacks.
void reset();

// Immediate mode
void begin(GLenum mode);
void end();
void vertex2f(GLfloat x, GLfloat y);
void vertex3f(GLfloat x, GLfloat y, GLfloat z);
void vertex3d(GLdouble x, GLdouble y, GLdouble z);
void vertex3fv(const GLfloat* v);
void color3f(GLfloat r, GLfloat g, GLfloat b);
void color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void texCoord2f(GLfloat s, GLfloat t);
void texCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void normal3f(GLfloat x, GLfloat y, GLfloat z);

// Scalar variants the older widgets call (Histogram: glVertex2d/glVertex2i/
// glColor3d; ViewportVR: glVertex2d; overlay/curve code: glColor4d).
inline void vertex2d(GLdouble x, GLdouble y) { vertex2f((GLfloat)x, (GLfloat)y); }
inline void vertex2i(GLint x, GLint y) { vertex2f((GLfloat)x, (GLfloat)y); }
inline void color3d(GLdouble r, GLdouble g, GLdouble b) { color3f((GLfloat)r, (GLfloat)g, (GLfloat)b); }
inline void color4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) { color4f((GLfloat)r, (GLfloat)g, (GLfloat)b, (GLfloat)a); }
inline void texCoord2i(GLint s, GLint t) { texCoord2f((GLfloat)s, (GLfloat)t); }

// Matrix stacks (projection / modelview / texture)
void matrixMode(GLenum mode);
void loadIdentity();
void loadMatrixf(const GLfloat* m);
void multMatrixf(const GLfloat* m);
void pushMatrix();
void popMatrix();
void translatef(GLfloat x, GLfloat y, GLfloat z);
void rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void scalef(GLfloat x, GLfloat y, GLfloat z);
void ortho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
           GLdouble nearVal, GLdouble farVal);
void frustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
             GLdouble nearVal, GLdouble farVal);
void getFloatv(GLenum pname, GLfloat* out);
void getDoublev(GLenum pname, GLdouble* out);

// Read back the current projection/modelview (column-major).  Used by the
// macOS bridge that lets OFX plug-ins seed their own compat layer with the
// matrices the host established for the overlay draw.
void getMatrices(GLfloat* projection, GLfloat* modelview);

// Double variants used by the overlays and the curve editor.
inline void rotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    rotatef((GLfloat)angle, (GLfloat)x, (GLfloat)y, (GLfloat)z);
}
inline void translated(GLdouble x, GLdouble y, GLdouble z)
{
    translatef((GLfloat)x, (GLfloat)y, (GLfloat)z);
}
inline void multMatrixd(const GLdouble* m)
{
    GLfloat f[16];
    for (int i = 0; i < 16; ++i) {
        f[i] = (GLfloat)m[i];
    }
    multMatrixf(f);
}

// The client-attribute stack is fixed-function state that no longer exists in a
// core profile; the compat layer tracks client arrays itself, so these are
// no-ops kept only so the call sites compile and stay symmetric.
inline void pushClientAttrib(GLbitfield) {}
inline void popClientAttrib() {}

// State
void enable(GLenum cap);
void disable(GLenum cap);
void alphaFunc(GLenum func, GLclampf ref);
void lineStipple(GLint factor, GLushort pattern);
void pushAttrib(GLbitfield mask);
void popAttrib();
void hint(GLenum target, GLenum mode);

// Client arrays (legacy, no VAO)
void enableClientState(GLenum cap);
void disableClientState(GLenum cap);
void vertexPointer(GLint size, GLenum type, GLsizei stride, const void* ptr);
void colorPointer(GLint size, GLenum type, GLsizei stride, const void* ptr);
void texCoordPointer(GLint size, GLenum type, GLsizei stride, const void* ptr);
void normalPointer(GLenum type, GLsizei stride, const void* ptr);
void clientActiveTexture(GLenum tex);

// Buffer / draw
void bindBuffer(GLenum target, GLuint buffer);
void drawArrays(GLenum mode, GLint first, GLsizei count);
void drawElements(GLenum mode, GLsizei count, GLenum type, const void* indices);

// Attribute arrays used directly by the app (e.g. the particle "psize"
// attribute): recorded and re-applied inside the draw call, because the app
// never binds a VAO (illegal in core).
void enableVertexAttribArray(GLuint index);
void disableVertexAttribArray(GLuint index);
void vertexAttribPointer(GLuint index, GLint size, GLenum type,
                         GLboolean normalized, GLsizei stride, const void* ptr);

} // namespace GLCompat
} // namespace Natron

// --- Map the legacy fixed-function names onto the compat layer -------------
//
// The compat layer is used on every platform: on macOS because a 4.1 core
// context has no fixed-function pipeline, and on Windows/Linux because the GUI
// drawing code is shared with the macOS port (their compatibility context also
// compiles the shaders, and their OFX plug-ins keep using the real GL entry
// points they call directly).
/* The compat layer replaces the fixed-function entry points only where the
   context has none: macOS, whose maximum profile is 4.1 core.  Windows and Linux
   keep Qt's compatibility context, where the real entry points exist and the
   ported `#version 410 core` shaders are fed by the legacy client arrays the
   legacy API maps onto generic attribs (glVertexPointer -> attrib 0, ...).
   Enabling the macros there replaced a working native path with an emulation:
   the 3D viewport came out with black patches on a 3266-part / 1M-vertex model.
   Verified on Windows: macros off renders the viewport correctly. */
#if !defined(NATRON_GUI_GLCOMPAT_NO_MACROS) && defined(__NATRON_OSX__)
#define glBegin        ::Natron::GLCompat::begin
#define glEnd          ::Natron::GLCompat::end
#define glVertex2f     ::Natron::GLCompat::vertex2f
#define glVertex2d     ::Natron::GLCompat::vertex2d
#define glVertex2i     ::Natron::GLCompat::vertex2i
#define glColor3d      ::Natron::GLCompat::color3d
#define glColor4d      ::Natron::GLCompat::color4d
#define glTexCoord2i   ::Natron::GLCompat::texCoord2i
#define glVertex3f     ::Natron::GLCompat::vertex3f
#define glVertex3d     ::Natron::GLCompat::vertex3d
#define glVertex3fv    ::Natron::GLCompat::vertex3fv
#define glColor3f      ::Natron::GLCompat::color3f
#define glColor4f      ::Natron::GLCompat::color4f
#define glTexCoord2f   ::Natron::GLCompat::texCoord2f
#define glTexCoord4f   ::Natron::GLCompat::texCoord4f
#define glNormal3f     ::Natron::GLCompat::normal3f

#define glMatrixMode   ::Natron::GLCompat::matrixMode
#define glLoadIdentity ::Natron::GLCompat::loadIdentity
#define glLoadMatrixf  ::Natron::GLCompat::loadMatrixf
#define glMultMatrixf  ::Natron::GLCompat::multMatrixf
#define glPushMatrix   ::Natron::GLCompat::pushMatrix
#define glPopMatrix    ::Natron::GLCompat::popMatrix
#define glTranslatef   ::Natron::GLCompat::translatef
#define glTranslated   ::Natron::GLCompat::translated
#define glRotatef      ::Natron::GLCompat::rotatef
#define glRotated      ::Natron::GLCompat::rotated
#define glScalef       ::Natron::GLCompat::scalef
#define glOrtho        ::Natron::GLCompat::ortho
#define glFrustum      ::Natron::GLCompat::frustum
#define glGetFloatv    ::Natron::GLCompat::getFloatv
#define glGetDoublev   ::Natron::GLCompat::getDoublev
#define glMultMatrixd  ::Natron::GLCompat::multMatrixd
#define glPushClientAttrib ::Natron::GLCompat::pushClientAttrib
#define glPopClientAttrib  ::Natron::GLCompat::popClientAttrib

#define glEnable       ::Natron::GLCompat::enable
#define glDisable      ::Natron::GLCompat::disable
#define glAlphaFunc    ::Natron::GLCompat::alphaFunc
#define glLineStipple  ::Natron::GLCompat::lineStipple
#define glPushAttrib   ::Natron::GLCompat::pushAttrib
#define glPopAttrib    ::Natron::GLCompat::popAttrib
#define glHint         ::Natron::GLCompat::hint

#define glEnableClientState      ::Natron::GLCompat::enableClientState
#define glDisableClientState     ::Natron::GLCompat::disableClientState
#define glVertexPointer          ::Natron::GLCompat::vertexPointer
#define glColorPointer           ::Natron::GLCompat::colorPointer
#define glTexCoordPointer        ::Natron::GLCompat::texCoordPointer
#define glNormalPointer          ::Natron::GLCompat::normalPointer
#define glClientActiveTexture    ::Natron::GLCompat::clientActiveTexture

#define glBindBuffer             ::Natron::GLCompat::bindBuffer
#define glDrawArrays             ::Natron::GLCompat::drawArrays
#define glDrawElements           ::Natron::GLCompat::drawElements

#define glEnableVertexAttribArray  ::Natron::GLCompat::enableVertexAttribArray
#define glDisableVertexAttribArray ::Natron::GLCompat::disableVertexAttribArray
#define glVertexAttribPointer      ::Natron::GLCompat::vertexAttribPointer

// ARB-suffixed entry points still used by ViewerGL (PBO uploads): map them to
// their core equivalents.
#define glBindBufferARB        glBindBuffer
#define glBufferDataARB        glBufferData
#define glMapBufferARB         glMapBuffer
#define glUnmapBufferARB       glUnmapBuffer
#define glGenBuffersARB        glGenBuffers
#define glDeleteBuffersARB     glDeleteBuffers
#define GL_PIXEL_UNPACK_BUFFER_ARB GL_PIXEL_UNPACK_BUFFER
#define GL_WRITE_ONLY_ARB      GL_WRITE_ONLY

#endif // NATRON_GUI_GLCOMPAT_NO_MACROS

#endif // NATRON_GUI_GLCOMPAT_H
