# ***** BEGIN LICENSE BLOCK *****
# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
# (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
#
# Natron is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# Natron is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
# ***** END LICENSE BLOCK *****

if(NOT glog_FOUND)
    add_subdirectory(gflags)
    add_subdirectory(glog)
endif()
add_subdirectory(hoedown)
add_subdirectory(libtess)
add_subdirectory(ufbx)
add_subdirectory(cgltf)
if(NATRON_HAVE_USD)
    # Vendored tinyusdz (Apache-2.0). Read-only USD support for ReadGeo:
    # enable the USDA + USDC readers and disable every optional feature,
    # converter, image/audio codec, tool and test. (At this pin the writer
    # translation units sit in an unconditional source list, so the options
    # only gate their compile definitions; unused objects are not linked.)
    # Result: a dependency-free static lib.
    set(TINYUSDZ_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    # Vendored code is not warning-clean under MinGW GCC; keep its warnings
    # non-fatal (the project's own -Werror policy does not apply here).
    set(TINYUSDZ_NO_WERROR ON CACHE BOOL "" FORCE)
    # tinyusdz disables C++ exceptions by default on non-MSVC, but its Win32
    # I/O path throws std::runtime_error -> enable exceptions under MinGW.
    set(TINYUSDZ_CXX_EXCEPTIONS ON CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_MODULE_USDA_READER ON CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_MODULE_USDC_READER ON CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_MODULE_USDA_WRITER OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_MODULE_USDC_WRITER OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_BUILTIN_IMAGE_LOADER OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_TYDRA OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_USDMTLX OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_USD_TO_GLTF OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_USDOBJ OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_USDFBX OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_USDVOX OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_OPENSUBDIV OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_EXR OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_COLORIO OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_AUDIO OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_ALAC_AUDIO OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_JSON OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_C_API OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_PXR_COMPAT_API OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_PYTHON OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_WITH_TIFF OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(TINYUSDZ_USE_CCACHE OFF CACHE BOOL "" FORCE)
    add_subdirectory(tinyusdz)
endif()
if(NOT Ceres_FOUND)
    add_subdirectory(ceres)
endif()
add_subdirectory(libmv)
add_subdirectory(openMVG)
add_subdirectory(qhttpserver)
