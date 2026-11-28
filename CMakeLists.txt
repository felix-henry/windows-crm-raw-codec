cmake_minimum_required(VERSION 3.20)
project(CRMCodec VERSION 0.1.0 LANGUAGES CXX RC)

if(NOT WIN32)
    message(FATAL_ERROR "CRMCodec only supports Windows.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "CRMCodec requires a 64-bit (x64 or ARM64) build configuration.")
endif()

string(TOUPPER "${CMAKE_SYSTEM_PROCESSOR}" _CRM_PROC)
if(_CRM_PROC MATCHES "ARM64|AARCH64")
    set(_CRM_OPENMP_ARCH "arm64")
else()
    set(_CRM_OPENMP_ARCH "x64")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LIBRAW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/LibRaw" CACHE PATH "Path to LibRaw source/build directory")
set(LIBRAW_INCLUDE_DIR "${LIBRAW_ROOT}")
set(LIBRAW_IMPORT_LIB "${LIBRAW_ROOT}/lib/libraw.lib")
set(LIBRAW_RUNTIME_DLL "${LIBRAW_ROOT}/bin/libraw.dll")

if(NOT EXISTS "${LIBRAW_IMPORT_LIB}" OR NOT EXISTS "${LIBRAW_RUNTIME_DLL}")
    message(FATAL_ERROR
        "Prebuilt LibRaw binaries not found at:\n"
        "  ${LIBRAW_IMPORT_LIB}\n"
        "  ${LIBRAW_RUNTIME_DLL}\n"
        "Run scripts\\build.ps1 or build LibRaw from a VS Developer Prompt via:\n"
        "  cd third_party\\LibRaw && nmake -f Makefile.msvc \"COPT_OPT=/openmp\" bin\\libraw.dll lib\\libraw.lib")
endif()

add_library(LibRaw::LibRaw SHARED IMPORTED GLOBAL)
set_target_properties(LibRaw::LibRaw PROPERTIES
    IMPORTED_IMPLIB "${LIBRAW_IMPORT_LIB}"
    IMPORTED_LOCATION "${LIBRAW_RUNTIME_DLL}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIBRAW_INCLUDE_DIR}"
)

# Locate vcomp140.dll when LibRaw is built with OpenMP
set(VCOMP140_DLL "" CACHE FILEPATH "Optional path to ${_CRM_OPENMP_ARCH} vcomp140.dll (OpenMP runtime)")
if(NOT VCOMP140_DLL AND DEFINED ENV{VCToolsRedistDir})
    file(GLOB _vcomp_candidates "$ENV{VCToolsRedistDir}/${_CRM_OPENMP_ARCH}/Microsoft.VC*.OpenMP/vcomp140.dll")
    if(_vcomp_candidates)
        list(GET _vcomp_candidates 0 VCOMP140_DLL)
    endif()
endif()
if(NOT VCOMP140_DLL)
    file(GLOB _vcomp_candidates
        "C:/Program Files/Microsoft Visual Studio/*/Community/VC/Redist/MSVC/*/${_CRM_OPENMP_ARCH}/Microsoft.VC*.OpenMP/vcomp140.dll"
        "C:/Program Files/Microsoft Visual Studio/*/Enterprise/VC/Redist/MSVC/*/${_CRM_OPENMP_ARCH}/Microsoft.VC*.OpenMP/vcomp140.dll"
        "C:/Program Files/Microsoft Visual Studio/*/BuildTools/VC/Redist/MSVC/*/${_CRM_OPENMP_ARCH}/Microsoft.VC*.OpenMP/vcomp140.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/*/BuildTools/VC/Redist/MSVC/*/${_CRM_OPENMP_ARCH}/Microsoft.VC*.OpenMP/vcomp140.dll"
    )
    if(_vcomp_candidates)
        list(GET _vcomp_candidates 0 VCOMP140_DLL)
    endif()
endif()

# ----------------------------------------------------------------------------
# CRMThumbnailProvider.dll - Native Shell IThumbnailProvider COM DLL (.crm)
# ----------------------------------------------------------------------------
add_library(CRMThumbnailProvider SHARED
    src/DllMain.cpp
    src/ClassFactory.cpp
    src/ClassFactory.h
    src/CrmThumbnailProvider.cpp
    src/CrmThumbnailProvider.h
    src/CrmProbe.cpp
    src/CrmProbe.h
    src/StreamDatastream.cpp
    src/StreamDatastream.h
    src/Registry.cpp
    src/Registry.h
    src/ComUtil.h
    src/Guid.h
    src/Version.h
    src/CRMCodec.def
    src/CRMCodec.rc
)

set_target_properties(CRMThumbnailProvider PROPERTIES
    OUTPUT_NAME "CRMThumbnailProvider"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

target_compile_definitions(CRMThumbnailProvider PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
)

target_compile_options(CRMThumbnailProvider PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(CRMThumbnailProvider PRIVATE
    LibRaw::LibRaw
    delayimp
    windowscodecs
    gdi32
    ole32
    advapi32
    shell32
    shlwapi
)

target_link_options(CRMThumbnailProvider PRIVATE
    "/DELAYLOAD:libraw.dll"
)

add_custom_command(TARGET CRMThumbnailProvider POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${LIBRAW_RUNTIME_DLL}"
        "$<TARGET_FILE_DIR:CRMThumbnailProvider>/libraw.dll"
    COMMENT "Copying libraw.dll alongside CRMThumbnailProvider.dll"
)

if(VCOMP140_DLL AND EXISTS "${VCOMP140_DLL}")
    message(STATUS "Found OpenMP runtime: ${VCOMP140_DLL}")
    add_custom_command(TARGET CRMThumbnailProvider POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VCOMP140_DLL}"
            "$<TARGET_FILE_DIR:CRMThumbnailProvider>/vcomp140.dll"
        COMMENT "Copying vcomp140.dll alongside CRMThumbnailProvider.dll"
    )
endif()

# ----------------------------------------------------------------------------
# crm_probe.exe - Diagnostic & frame-decode CLI tool
# ----------------------------------------------------------------------------
add_executable(crm_probe
    tools/crm_probe.cpp
    src/CrmProbe.cpp
    src/CrmProbe.h
    src/StreamDatastream.cpp
    src/StreamDatastream.h
    src/ComUtil.h
    src/Version.h
)

set_target_properties(crm_probe PROPERTIES
    OUTPUT_NAME "crm_probe"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_compile_definitions(crm_probe PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
)

target_compile_options(crm_probe PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(crm_probe PRIVATE
    LibRaw::LibRaw
    windowscodecs
    ole32
    shlwapi
)

# ----------------------------------------------------------------------------
# test_thumb.exe - Shell IThumbnailProvider & concurrency verification CLI
# ----------------------------------------------------------------------------
add_executable(test_thumb
    tools/test_thumb.cpp
    src/ComUtil.h
    src/Guid.h
)

set_target_properties(test_thumb PROPERTIES
    OUTPUT_NAME "test_thumb"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_compile_definitions(test_thumb PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

target_compile_options(test_thumb PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(test_thumb PRIVATE
    windowscodecs
    ole32
    shell32
    shlwapi
    gdi32
)
