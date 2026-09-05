cmake_minimum_required(VERSION 3.20)
project(MaaFastcap CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

if(NOT WIN32)
    message(FATAL_ERROR "MaaFastcap is Windows-only (x64).")
endif()

if(NOT CMAKE_GENERATOR_PLATFORM STREQUAL "x64")
    message(FATAL_ERROR "Generate for x64 only (use -A x64 or \"Visual Studio 17 2022\" with x64 platform).")
endif()

# ---- Sources -----------------------------------------------------------------

# Embed the on-device binaries (DroidCast APK + minitouch) into the DLL so
# the output is self-contained — no need to ship these next to MaaCore.
# The generated .cpp goes into the build tree and is produced at CONFIGURE
# time. (A custom build command is fragile under the VS generator — MSBuild
# occasionally "succeeds" without running it. The inputs are committed
# binaries that never change between builds, so configure-time generation is
# strictly simpler.)
set(GEN_RESOURCES_CPP "${CMAKE_CURRENT_BINARY_DIR}/resources_data.cpp")
execute_process(
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/embed_resources.py"
            "${CMAKE_SOURCE_DIR}/externals/DroidCast-debug-1.3.0.apk"
            "${CMAKE_SOURCE_DIR}/externals/minitouch"
            "${GEN_RESOURCES_CPP}"
    RESULT_VARIABLE _embed_result
)
if(NOT _embed_result EQUAL 0)
    message(FATAL_ERROR "embed_resources.py failed (${_embed_result}) — see output above.")
endif()

set(MAABASE_SOURCES
    src/MaaFastcap.cpp
    "${GEN_RESOURCES_CPP}"   # generated
)

set(MAABASE_SOURCES
    src/MaaFastcap.cpp
    "${GEN_RESOURCES_CPP}"   # generated
)

add_library(MaaFastcap SHARED ${MAABASE_SOURCES})

# The generated hex-array file is ~25 MB of const data — no point optimising
# it. Compiling it with /Od keeps the Release build fast.
set_source_files_properties("${GEN_RESOURCES_CPP}" PROPERTIES COMPILE_OPTIONS "/Od")

# Strip the default "lib" prefix; the DLL must be named exactly MaaAdbControlUnit.dll.
set_target_properties(MaaFastcap PROPERTIES
    OUTPUT_NAME "MaaAdbControlUnit"
    PREFIX ""
    DEBUG_POSTFIX ""
    RELEASE_POSTFIX ""
)

# ---- OpenCV import library + headers ----------------------------------------
# The user must place opencv_world4_maa.dll (from the MAA client root, e.g.
# E:\MAA\Arknights\opencv_world4_maa.dll) at:
#     externals/opencv_world4_maa.dll
# and run scripts/build_import_lib.ps1 to generate:
#     externals/opencv_world4_maa.lib
# (The CI workflow does this automatically.)
#
# The compile-time headers (~3 MB of core+imgproc+imgcodecs) are fetched
# separately by scripts/install_opencv.ps1 into externals/opencv/include/.

set(OPENCV_LIB     "${CMAKE_SOURCE_DIR}/externals/opencv_world4_maa.lib")
set(OPENCV_INCLUDE "${CMAKE_SOURCE_DIR}/externals/opencv/include")

if(EXISTS "${OPENCV_LIB}")
    set(_OPENCV_DLL_DIR "${CMAKE_SOURCE_DIR}/externals")
else()
    message(FATAL_ERROR
        "opencv_world4_maa.lib not found at ${OPENCV_LIB}.\n"
        "  1) Copy opencv_world4_maa.dll from the MAA client root to externals/\n"
        "  2) Run scripts/build_import_lib.ps1 (or let the CI workflow run).")
endif()

if(EXISTS "${OPENCV_INCLUDE}/opencv2/core/mat.hpp")
    target_include_directories(MaaFastcap PRIVATE
        "${OPENCV_INCLUDE}"
        "${CMAKE_SOURCE_DIR}/externals"   # stb_image.h
        "${CMAKE_SOURCE_DIR}/src"         # resources_data.h (included by the generated cpp)
    )
else()
    message(WARNING
        "OpenCV headers missing at ${OPENCV_INCLUDE}.\n"
        "  Run scripts/install_opencv.ps1 (the CI workflow does this for you).")
endif()

# ---- Defines / flags ---------------------------------------------------------

target_compile_definitions(MaaFastcap PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)

target_compile_options(MaaFastcap PRIVATE
    /W4
    /permissive-
    /Zc:__cplusplus
)

# ---- Link --------------------------------------------------------------------

target_link_libraries(MaaFastcap PRIVATE
    "${OPENCV_LIB}"
    Ws2_32.lib
    Shell32.lib
)

# Embed the absolute path to opencv_world4_maa.dll in the generated DLL's
# import search. This is purely a search hint — at runtime the DLL must live
# somewhere on PATH or beside the output DLL (which the install script handles).
target_link_directories(MaaFastcap PRIVATE "${_OPENCV_DLL_DIR}")