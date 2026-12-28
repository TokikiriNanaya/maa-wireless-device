cmake_minimum_required(VERSION 3.20)
project(MaaFastcap CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "MaaFastcap is Windows-only (x64).")
endif()

if(NOT CMAKE_GENERATOR_PLATFORM STREQUAL "x64")
    message(FATAL_ERROR "Generate for x64 only (use -A x64 or \"Visual Studio 17 2022\" with x64 platform).")
endif()

# ---- Sources -----------------------------------------------------------------

# Embed the on-device binaries (DroidCast APK + minitouch) into the DLL as
# Win32 RCDATA resources so the output is self-contained. The .rc is produced
# from a template with absolute paths baked in (rc.exe resolves RCDATA file
# paths relative to its working directory, so absolute paths are the safe
# choice under the VS generator).
set(DROIDCAST_APK "${CMAKE_SOURCE_DIR}/externals/DroidCast-debug-1.3.0.apk")
set(MINITOUCH_BIN "${CMAKE_SOURCE_DIR}/externals/minitouch")
configure_file(
    "${CMAKE_SOURCE_DIR}/src/resources.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/resources.rc"
    @ONLY
)

set(MAABASE_SOURCES
    src/MaaFastcap.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/resources.rc"
)

add_library(MaaFastcap SHARED ${MAABASE_SOURCES})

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
        "${CMAKE_SOURCE_DIR}/externals"   # (legacy: stb_image.h — no longer used since v2.0.10 decodes via cv::imdecode)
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

# Also stage the same binary as MaaLinuxControlUnit.dll for MAA v6.23.5+'s
# MaaFwController (TouchMode="MaaFw", extras.control_unit="MaaLinuxControlUnit").
add_custom_command(TARGET MaaFastcap POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:MaaFastcap>"
        "$<TARGET_FILE_DIR:MaaFastcap>/MaaLinuxControlUnit.dll"
    VERBATIM
)
