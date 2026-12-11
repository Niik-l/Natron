/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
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

#ifndef NATRON_GLOBAL_GLCOMPAT_HOOKS_H
#define NATRON_GLOBAL_GLCOMPAT_HOOKS_H

#include "Global/Macros.h"

/**
 * @brief Hooks into the fixed-function emulation of Gui/GLCompat.*.
 *
 * GLProtectAttrib/GLProtectMatrix only know the real fixed-function entry
 * points. On a core profile - and on every platform since the compat layer is
 * compiled in everywhere - the emulation keeps its own attribute and matrix
 * state, which those two helpers therefore never restore: a protected scope
 * that enables a tracked capability (GL_TEXTURE_2D, GL_ALPHA_TEST,
 * GL_LINE_STIPPLE) or transforms the matrix left the emulation unbalanced for
 * every later draw in the same context (the timeline's ruler and the GL text
 * were the visible victims).
 *
 * Gui/GLCompat.cpp installs these pointers on its first use, so a platform
 * with a real compatibility profile - where the emulation never runs - keeps
 * them null and pays nothing.
 */
typedef void (*GLCompatAttribPushFn)(GLbitfield mask);
typedef void (*GLCompatAttribPopFn)();
typedef void (*GLCompatMatrixPushFn)(GLenum mode);
typedef void (*GLCompatMatrixPopFn)(GLenum mode);

inline GLCompatAttribPushFn glCompatAttribPush = nullptr;
inline GLCompatAttribPopFn glCompatAttribPop = nullptr;
inline GLCompatMatrixPushFn glCompatMatrixPush = nullptr;
inline GLCompatMatrixPopFn glCompatMatrixPop = nullptr;

#endif // NATRON_GLOBAL_GLCOMPAT_HOOKS_H
