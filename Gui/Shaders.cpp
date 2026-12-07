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
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Shaders.h"

#include <stdexcept>

NATRON_NAMESPACE_ENTER

const char* fragRGB =
    "#version 410 core\n"
    "in vec2 vTexCoord;\n"
    "uniform sampler2D Tex;\n"
    "uniform float gain;\n"
    "uniform float offset;\n"
    "uniform int lut;\n"
    "uniform float gamma;\n"
    "out vec4 fragColor;\n"
    "\n"
    "float linear_to_srgb(float c) {\n"
    "    return (c<=0.0031308) ? (12.92*c) : (((1.0+0.055)*pow(c,1.0/2.4))-0.055);\n"
    "}\n"
    "float linear_to_rec709(float c) {\n"
    "    return (c<0.018) ? (4.500*c) : (1.099*pow(c,0.45) - 0.099);\n"
    "}\n"
    "float linear_to_bt1886(float c) {\n"
    "    return pow(c,1.0/2.4);\n"
    "}\n"
    "void main() {\n"
    "    vec4 color_tmp = texture(Tex, vTexCoord);\n"
    "    color_tmp.rgb = (color_tmp.rgb * gain) + offset;\n"
    "    if (lut == 0) {\n"
    "       color_tmp.r = linear_to_srgb(color_tmp.r);\n"
    "       color_tmp.g = linear_to_srgb(color_tmp.g);\n"
    "       color_tmp.b = linear_to_srgb(color_tmp.b);\n"
    "   } else if (lut == 2) {\n"
    "       color_tmp.r = linear_to_rec709(color_tmp.r);\n"
    "       color_tmp.g = linear_to_rec709(color_tmp.g);\n"
    "       color_tmp.b = linear_to_rec709(color_tmp.b);\n"
    "   } else if (lut == 3) {\n"
    "       color_tmp.r = linear_to_bt1886(color_tmp.r);\n"
    "       color_tmp.g = linear_to_bt1886(color_tmp.g);\n"
    "       color_tmp.b = linear_to_bt1886(color_tmp.b);\n"
    "   }\n"
    "   if (gamma <= 0.) {\n"
    "       color_tmp.r = (color_tmp.r >= 1.) ? 1. : 0.;\n"
    "       color_tmp.g = (color_tmp.g >= 1.) ? 1. : 0.;\n"
    "       color_tmp.b = (color_tmp.b >= 1.) ? 1. : 0.;\n"
    "   } else {\n"
    "       color_tmp.r = pow(color_tmp.r, 1./gamma);\n"
    "       color_tmp.g = pow(color_tmp.g, 1./gamma);\n"
    "       color_tmp.b = pow(color_tmp.b, 1./gamma);\n"
    "   }\n"
    "    fragColor = color_tmp;\n"
    "}\n";
const char* vertRGB =
    "#version 410 core\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 2) in vec2 aUV;\n"
    "uniform mat4 u_mvp;\n"
    "out vec2 vTexCoord;\n"
    "void main()\n"
    "{\n"
    "   vTexCoord = aUV;\n"
    "   gl_Position = u_mvp * vec4(aPos, 1.0);\n"
    "}\n";

/*There's a black texture used for when the user disconnect the viewer
   It's not just a shader,because we still need coordinates feedback.
 */
const char* blackFrag =
    "#version 410 core\n"
    "in vec2 vTexCoord;\n"
    "uniform sampler2D Tex;\n"
    "out vec4 fragColor;\n"
    "void main()\n"
    "{\n"
    "    fragColor = texture(Tex, vTexCoord);\n"
    "}\n";
const char *histogramComputationVertex_vert =
    "#version 410 core\n"
    "layout(location = 0) in vec2 TexCoord;\n"
    "uniform sampler2DRect Tex;\n"
    "uniform int channel;\n"
    "void main()\n"
    "{\n"
    "    vec4 c = texture(Tex, TexCoord.xy);\n"
    "    float sel = 0.0;\n"
    "    if (channel == 0) {        // luminance\n"
    "        sel = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;\n"
    "    } else if (channel == 1) { // red\n"
    "        sel = c.r;\n"
    "    } else if (channel == 2) { // green\n"
    "        sel = c.g;\n"
    "    } else if (channel == 3) { // blue\n"
    "        sel = c.b;\n"
    "    } else if (channel == 4) { // alpha\n"
    "        sel = c.a;\n"
    "    }\n"
    "    sel = clamp(sel, 0.0, 1.0);\n"
    "    // x in [-1,1], inset by one bin so the outermost bins stay visible\n"
    "    gl_Position = vec4((2.0 - 4.0 / 257.0) * sel - 1.0 + 2.0 / 257.0, 0.0, 0.0, 1.0);\n"
    "}\n";
const char *histogramRendering_frag =
    "#version 410 core\n"
    "uniform int channel;\n"
    "out vec4 fragColor;\n"
    "void main()\n"
    "{\n"
    "    if (channel == 0) {\n"
    "        fragColor = vec4(0.8, 0.8, 0.8, 0.8);\n"
    "    } else if (channel == 1) {\n"
    "        fragColor = vec4(1.0, 0.0, 0.0, 0.8);\n"
    "    } else if (channel == 2) {\n"
    "        fragColor = vec4(0.0, 1.0, 0.0, 0.8);\n"
    "    } else if (channel == 3) {\n"
    "        fragColor = vec4(0.0, 0.0, 1.0, 0.8);\n"
    "    } else {\n"
    "        fragColor = vec4(1.0);\n"
    "    }\n"
    "}\n";
const char *histogramRenderingVertex_vert =
    "#version 410 core\n"
    "layout(location = 0) in vec3 TexCoord;\n"
    "uniform sampler2DRect HistogramTex;\n"
    "uniform sampler2DRect MaximumRedTex;\n"
    "uniform sampler2DRect MaximumGreenTex;\n"
    "uniform sampler2DRect MaximumBlueTex;\n"
    "void main()\n"
    "{\n"
    "    vec4 c = texture(HistogramTex, TexCoord.xy);\n"
    "    float bottom = TexCoord.z;\n"
    "    float maximumRed   = texture(MaximumRedTex,   vec2(0.5, 0.5)).r;\n"
    "    float maximumGreen = texture(MaximumGreenTex, vec2(0.5, 0.5)).r;\n"
    "    float maximumBlue  = texture(MaximumBlueTex,  vec2(0.5, 0.5)).r;\n"
    "    float maximum = max(max(maximumRed, maximumGreen), maximumBlue);\n"
    "    if (maximum == 0.0) {\n"
    "        maximum = 1000000.0;\n"
    "    }\n"
    "    float x = (2.0 - 4.0 / 257.0) * (TexCoord.x / 255.0) - 1.0 + 2.0 / 257.0;\n"
    "    float y = (bottom == 1.0) ? -1.0 : 2.0 * (c.r / maximum) - 1.0;\n"
    "    gl_Position = vec4(x, y, 0.0, 1.0);\n"
    "}\n";
/* Unused, kept for API compatibility: a core-profile full-screen quad. */
const char* minimal_vert =
    "#version 410 core\n"
    "void main()\n"
    "{\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
/* Vertex stage for the 4:1 max-reduction: an attribute-less full-screen quad
   (gl_VertexID), so it works on a core profile with no client arrays. */
const char *histogramMaximum_vert =
    "#version 410 core\n"
    "void main()\n"
    "{\n"
    "    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
const char *histogramMaximum_frag =
    "#version 410 core\n"
    "uniform sampler2DRect Tex;\n"
    "out vec4 fragColor;\n"
    "void main()\n"
    "{\n"
    "    vec4 a, b, c, d;\n"
    "    vec2 texCoord = gl_FragCoord.xy;\n"
    "    texCoord.s = (texCoord.s - 0.5) * 4.0 + 0.5;\n"
    "    a = texture(Tex, texCoord.st);\n"
    "    vec2 texCoord1 = texCoord.st + vec2(1.0, 0.0);\n"
    "    vec2 texCoord2 = texCoord.st + vec2(2.0, 0.0);\n"
    "    vec2 texCoord3 = texCoord.st + vec2(3.0, 0.0);\n"
    "    b = (texCoord1.s <= 256.0) ? texture(Tex, texCoord1) : a;\n"
    "    c = (texCoord2.s <= 256.0) ? texture(Tex, texCoord2) : a;\n"
    "    d = (texCoord3.s <= 256.0) ? texture(Tex, texCoord3) : a;\n"
    "    fragColor = vec4(max(max(a.r, b.r), max(c.r, d.r)), 0.0, 0.0, 1.0);\n"
    "}\n";


NATRON_NAMESPACE_EXIT
