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

include(FindPkgConfig)

pkg_check_modules(Cairo REQUIRED IMPORTED_TARGET cairo fontconfig)

# Dev nodes dependencies
find_package(OpenImageIO QUIET)
if(OpenImageIO_FOUND)
    message(STATUS "OpenImageIO found — Deep nodes will have full EXR support")
else()
    message(STATUS "OpenImageIO not found — Deep nodes will have limited functionality")
endif()

# Alembic support for ReadGeo and ReadAlembicCamera
find_library(ALEMBIC_LIBRARY NAMES Alembic HINTS /c/msys64/mingw64/lib)
find_path(ALEMBIC_INCLUDE_DIR NAMES Alembic/AbcGeom/All.h HINTS /c/msys64/mingw64/include)
if(ALEMBIC_LIBRARY AND ALEMBIC_INCLUDE_DIR)
    message(STATUS "Alembic found — ReadGeo and ReadAlembicCamera will have Alembic support")
    set(NATRON_HAVE_ALEMBIC ON)
else()
    message(STATUS "Alembic not found — ReadGeo will have limited functionality")
    set(NATRON_HAVE_ALEMBIC OFF)
endif()

file(GLOB NatronEngine_HEADERS *.h)
file(GLOB NatronEngine_SOURCES *.cpp)

# Dev nodes — custom node extensions
file(GLOB DevDeep_HEADERS Dev/Deep/*.h)
file(GLOB DevDeep_SOURCES Dev/Deep/*.cpp)
file(GLOB DevScene3D_HEADERS Dev/Scene3D/*.h)
file(GLOB DevScene3D_SOURCES Dev/Scene3D/*.cpp)
file(GLOB DevParticles_HEADERS Dev/Particles/*.h)
file(GLOB DevParticles_SOURCES Dev/Particles/*.cpp)
file(GLOB DevChannel_HEADERS Dev/Channel/*.h)
file(GLOB DevChannel_SOURCES Dev/Channel/*.cpp)
file(GLOB DevTransform_HEADERS Dev/Transform/*.h)
file(GLOB DevTransform_SOURCES Dev/Transform/*.cpp)
file(GLOB DevColor_HEADERS Dev/Color/*.h)
file(GLOB DevColor_SOURCES Dev/Color/*.cpp)
file(GLOB DevPostFX_HEADERS Dev/PostFX/*.h)
file(GLOB DevPostFX_SOURCES Dev/PostFX/*.cpp)
file(GLOB DevKeyer_HEADERS Dev/Keyer/*.h)
file(GLOB DevKeyer_SOURCES Dev/Keyer/*.cpp)
file(GLOB DevVR_HEADERS Dev/VR/*.h)
file(GLOB DevVR_SOURCES Dev/VR/*.cpp)
file(GLOB DevMask_HEADERS Dev/Mask/*.h)
file(GLOB DevMask_SOURCES Dev/Mask/*.cpp)
file(GLOB DevMaskParsers_HEADERS Dev/Mask/parsers/*.h)
file(GLOB DevMaskParsers_SOURCES Dev/Mask/parsers/*.cpp)
if(NATRON_CYCLES)
    file(GLOB DevCycles_HEADERS Dev/Cycles/*.h)
    file(GLOB DevCycles_SOURCES Dev/Cycles/*.cpp)
endif()
if(NATRON_FASTVOLUME)
    file(GLOB DevFastVolume_HEADERS Dev/FastVolume/*.h)
    file(GLOB DevFastVolume_SOURCES Dev/FastVolume/*.cpp)
endif()
list(APPEND NatronEngine_HEADERS ${DevDeep_HEADERS} ${DevScene3D_HEADERS} ${DevParticles_HEADERS} ${DevChannel_HEADERS} ${DevTransform_HEADERS} ${DevColor_HEADERS} ${DevPostFX_HEADERS} ${DevKeyer_HEADERS} ${DevVR_HEADERS} ${DevMask_HEADERS} ${DevMaskParsers_HEADERS})
list(APPEND NatronEngine_SOURCES ${DevDeep_SOURCES} ${DevScene3D_SOURCES} ${DevParticles_SOURCES} ${DevChannel_SOURCES} ${DevTransform_SOURCES} ${DevColor_SOURCES} ${DevPostFX_SOURCES} ${DevKeyer_SOURCES} ${DevVR_SOURCES} ${DevMask_SOURCES} ${DevMaskParsers_SOURCES})
if(NATRON_CYCLES)
    list(APPEND NatronEngine_HEADERS ${DevCycles_HEADERS})
    list(APPEND NatronEngine_SOURCES ${DevCycles_SOURCES})
endif()
if(NATRON_FASTVOLUME)
    list(APPEND NatronEngine_HEADERS ${DevFastVolume_HEADERS})
    list(APPEND NatronEngine_SOURCES ${DevFastVolume_SOURCES})
endif()

set(PYENGINE_OUT ${CMAKE_CURRENT_BINARY_DIR}/Qt${QT_VERSION_MAJOR})
set(PYENGINE_INCLUDE_DIRS ${PYSIDE_INCLUDE_DIRS} ${PYSIDE_INCLUDE_DIRS}/QtCore)
list(APPEND PYENGINE_INCLUDE_DIRS ${QTCORE_INCLUDE_DIRS} ${Python3_INCLUDE_DIRS} ${Boost_INCLUDE_DIRS})
list(TRANSFORM PYENGINE_INCLUDE_DIRS PREPEND "-I" OUTPUT_VARIABLE PYENGINE_INCS)
set(PYENGINE_HEADER PySide${PYSIDE_VERSION_MAJOR}_Engine_Python.h)

set(shiboken_args
    "-std=c++17" "--enable-parent-ctor-heuristic" "--use-isnull-as-nb_nonzero"
    "--avoid-protected-hack" "--enable-pyside-extensions"
    "-I." "-I.." "-I../Global" "-I../libs/OpenFX/include" ${PYENGINE_INCS}
    "-T${PYSIDE_TYPESYSTEMS}" "--output-directory=${PYENGINE_OUT}"
    "${PYENGINE_HEADER}" "typesystem_engine.xml")

execute_process(COMMAND ${Python3_EXECUTABLE} ../tools/utils/sourceList.py typesystem_engine.xml ${PYENGINE_OUT}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE PyEngine_SOURCES)
set_property(SOURCE ${PyEngine_SOURCES} PROPERTY SKIP_AUTOGEN ON)
add_custom_command(OUTPUT ${PyEngine_SOURCES}
    COMMAND ${CMAKE_COMMAND} -E env "LLVM_INSTALL_DIR=${NATRON_LLVM_INSTALL_DIR}" $<TARGET_FILE:${SHIBOKEN_EXE}> ${shiboken_args}
    COMMAND ${Python3_EXECUTABLE} ../tools/utils/sourceCleanup.py typesystem_engine.xml ${PYENGINE_OUT}
    DEPENDS ${SHIBOKEN_EXE} ${PYENGINE_HEADER} ${NatronEngine_HEADERS} ../tools/utils/sourceCleanup.py typesystem_engine.xml
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

if(UNIX AND NOT APPLE)
    set(XDG_LIBS ${X11_LIBRARIES})
    if(Wayland_FOUND)
        set(XDG_LIBS Wayland::Client Wayland::Egl ${XDG_LIBS})
        set(XDG_DEFS __NATRON_WAYLAND__)
    endif()
endif()


list(APPEND NatronEngine_SOURCES
    ${NatronEngine_SOURCES}
    ${PyEngine_SOURCES}
    ../Global/glad_source.c
    ../Global/FStreamsSupport.cpp
    ../Global/ProcInfo.cpp
    ../Global/PythonUtils.cpp
    ../Global/StrUtils.cpp
    ../libs/SequenceParsing/SequenceParsing.cpp
)
add_library(NatronEngine STATIC ${NatronEngine_HEADERS} ${NatronEngine_SOURCES})

# GCC 15 broke Eigen template instantiation at -O2; GCC 16 fixed it, and -O1 makes
# tracking/solving several times slower, so these build at -O2 now. If the final
# link fails with undefined references to Eigen internals, revert these to -O1.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "15")
    set_source_files_properties(
        TrackerContext.cpp
        TrackerContextPrivate.cpp
        TrackerFrameAccessor.cpp
        CameraTrackerNode.cpp
        PointCloudGeneratorNode.cpp
        PROPERTIES COMPILE_OPTIONS "-O2"
    )
endif()

# Exclude non-Qt include paths from AUTOMOC to prevent moc from parsing
# Python, Boost, and other third-party headers it doesn't need.
set_target_properties(NatronEngine PROPERTIES AUTOMOC_PATH_PREFIX OFF)

target_link_libraries(NatronEngine
    PUBLIC
        HostSupport
        PkgConfig::Cairo
    PRIVATE
        ${SHIBOKEN_LIB}
        ${PYSIDE_LIB}
        Qt::Core
        Qt::Concurrent
        Qt::Network
        Python3::Module
        ${XDG_LIBS}
        ceres
        hoedown
        mv
        openMVG
        tess
        $<$<BOOL:${OpenImageIO_FOUND}>:OpenImageIO::OpenImageIO>
)

# Link Boost separately so we can mark its includes as SYSTEM
target_link_libraries(NatronEngine PUBLIC Boost::headers Boost::serialization)

if(WIN32)
    #System library is required on windows to map network share names from drive letters
    target_link_libraries(NatronEngine PRIVATE mpr)
endif()

target_include_directories(NatronEngine
    PUBLIC
        ../Global/glad$<IF:$<CONFIG:Debug>,Deb,Rel>/include
    PRIVATE
        .
        ..
        ../Global
        ../libs/SequenceParsing
        Dev/Deep
        Dev/Scene3D
        Dev/Particles
        /c/msys64/mingw64/include/Imath
        Dev/Channel
        ${X11_INCLUDE_DIR}
)
if(NATRON_CYCLES)
    target_include_directories(NatronEngine SYSTEM PRIVATE
        ${NATRON_CYCLES_DIR}/src
        ${NATRON_CYCLES_DIR}/third_party/atomic
    )
    target_compile_definitions(NatronEngine PRIVATE
        NATRON_CYCLES
        CCL_NAMESPACE_BEGIN=namespace\ ccl\ {
        CCL_NAMESPACE_END=}
        WITH_EMBREE
        WITH_OPENIMAGEDENOISE
        WITH_OPENSUBDIV
        WITH_OCIO
        WITH_PUGIXML
        WITH_SYSTEM_PUGIXML
        WITH_OPENVDB
        WITH_NANOVDB
        NATRON_HAVE_OPENVDB
    )
    # Cycles needs _USE_MATH_DEFINES on Windows for M_PI in OpenSubdiv headers
    if(WIN32)
        target_compile_definitions(NatronEngine PRIVATE _USE_MATH_DEFINES)
    endif()
endif()
if(NATRON_FASTVOLUME)
    # GPU volume node: wgpu-native + system OpenVDB, independent of Cycles.
    target_include_directories(NatronEngine SYSTEM PRIVATE
        ${NATRON_WGPU_DIR}
        # also accept the raw release layout (include/webgpu/{webgpu,wgpu}.h)
        ${NATRON_WGPU_DIR}/include
        ${NATRON_WGPU_DIR}/include/webgpu
        /c/msys64/mingw64/include/Imath
        /c/msys64/mingw64/include/OpenEXR
    )
    # NATRON_HAVE_OPENVDB enables ReadVDB::getVDBDirect / VDBDirectData (the
    # data the node consumes). When Cycles is off this block is the only thing
    # enabling OpenVDB; CMake dedupes the define if Cycles also set it.
    target_compile_definitions(NatronEngine PRIVATE NATRON_FASTVOLUME NATRON_HAVE_OPENVDB)
    # LensDefocus / DeepDefocus GPU scatter (Engine/Dev/PostFX/DefocusGpu.cpp) uses the same wgpu
    target_compile_definitions(NatronEngine PRIVATE DEFOCUS_HAVE_WGPU)
    if(WIN32)
        target_compile_definitions(NatronEngine PRIVATE _USE_MATH_DEFINES)
    endif()
    # PRIVATE on a STATIC lib still propagates to the final executable link.
    if(WIN32)
        # MinGW links the DLL directly (no import lib needed).
        target_link_libraries(NatronEngine PRIVATE ${NATRON_WGPU_DIR}/wgpu_native.dll)
    elseif(APPLE)
        # macOS: link the release dylib. Its install_name is
        # "@rpath/libwgpu_native.dylib", so consumers only need an @loader_path
        # rpath plus a copy of the dylib beside the executable (App/Renderer
        # CMakeLists install that copy).
        target_link_libraries(NatronEngine PRIVATE
            ${NATRON_WGPU_DIR}/lib/libwgpu_native.dylib)
        target_link_options(NatronEngine INTERFACE "LINKER:-rpath,@loader_path")
    else()
        # Linux: link the release's static archive. Its libwgpu_native.so has
        # no SONAME, so linking that would bake the build path into Natron.
        # The Rust runtime inside the archive needs dl/pthread/m/rt.
        target_link_libraries(NatronEngine PRIVATE
            ${NATRON_WGPU_DIR}/libwgpu_native.a ${CMAKE_DL_LIBS} pthread m rt)
    endif()
    # Only supply the OpenVDB stack ourselves when Cycles isn't already linking
    # its own (bundled) copy — otherwise the system and bundled OpenVDB/TBB
    # would clash at link time. Matches the validated standalone build.
    if(NOT NATRON_CYCLES)
        target_link_libraries(NatronEngine PRIVATE
            openvdb tbb12 OpenEXR Imath Iex IlmThread)
    endif()
endif()
# Non-Qt includes that AUTOMOC/moc doesn't need — mark as SYSTEM to keep
# them out of moc's include search path (moc only needs Qt headers).
target_include_directories(NatronEngine SYSTEM PRIVATE
        ${PYSIDE_INCLUDE_DIRS}/QtCore
        ${Python3_INCLUDE_DIRS}
        ${SHIBOKEN_INCLUDE_DIRS}
        $<$<BOOL:${NATRON_HAVE_ALEMBIC}>:${ALEMBIC_INCLUDE_DIR}>
        $<$<BOOL:${NATRON_HAVE_ALEMBIC}>:/c/msys64/mingw64/include/Imath>
)
# Alembic link
if(NATRON_HAVE_ALEMBIC)
    target_include_directories(NatronEngine PRIVATE /c/msys64/mingw64/include/Imath)
    target_link_libraries(NatronEngine PRIVATE ${ALEMBIC_LIBRARY})
    target_compile_options(NatronEngine PRIVATE "-I/c/msys64/mingw64/include/Imath")
endif()
target_compile_definitions(NatronEngine
    PRIVATE
        $<$<BOOL:${BUILD_USER_NAME}>:NATRON_CUSTOM_BUILD_USER_TOKEN="${BUILD_USER_NAME}">
        NATRON_BUILD_NUMBER=0
        QT_NO_KEYWORDS
        ${XDG_DEFS}
        $<$<BOOL:${OpenImageIO_FOUND}>:NATRON_HAVE_OPENIMAGEIO>
        $<$<BOOL:${NATRON_HAVE_ALEMBIC}>:NATRON_HAVE_ALEMBIC>
        NATRON_HAVE_UFBX
        NATRON_HAVE_CGLTF
)
# ufbx (FBX) and cgltf (glTF/GLB) — vendored static libs under libs/, always on.
target_link_libraries(NatronEngine PRIVATE ufbx cgltf)
