cmake_minimum_required(VERSION 3.20)
project(CRMCodec VERSION 0.6.0 LANGUAGES CXX RC)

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

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(STATUS "CRMCodec configured for 64-bit (${_CRM_OPENMP_ARCH})")
endif()

# ----------------------------------------------------------------------------
# Compile HLSL Compute Shaders (fxc cs_5_0 -> header bytecode arrays)
# ----------------------------------------------------------------------------
file(GLOB _FXC_CANDIDATES LIST_DIRECTORIES false
    "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe"
    "$ENV{WindowsSdkDir}/bin/*/x64/fxc.exe"
    "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64/fxc.exe"
)
if(_FXC_CANDIDATES)
    list(SORT _FXC_CANDIDATES COMPARE NATURAL ORDER DESCENDING)
    list(GET _FXC_CANDIDATES 0 CRM_FXC_EXE)
endif()
if(NOT CRM_FXC_EXE)
    find_program(CRM_FXC_EXE fxc)
endif()
if(NOT CRM_FXC_EXE)
    message(FATAL_ERROR "Windows SDK fxc.exe not found (required for HLSL compute shaders).")
endif()
message(STATUS "Using HLSL shader compiler: ${CRM_FXC_EXE}")

set(CRM_SHADER_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${CRM_SHADER_GEN_DIR}")
set(CRM_HLSL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/CrmDebayer.hlsl")

function(crm_add_hlsl_cs ENTRY OUT_HEADER VAR_NAME)
    add_custom_command(
        OUTPUT "${CRM_SHADER_GEN_DIR}/${OUT_HEADER}"
        COMMAND "${CRM_FXC_EXE}" /nologo /WX /T cs_5_0 /E "${ENTRY}" /Fh "${CRM_SHADER_GEN_DIR}/${OUT_HEADER}" /Vn "${VAR_NAME}" "${CRM_HLSL_SRC}"
        DEPENDS "${CRM_HLSL_SRC}"
        COMMENT "Compiling HLSL compute shader ${ENTRY} -> ${OUT_HEADER}"
        VERBATIM
    )
endfunction()

crm_add_hlsl_cs(CSDebayerToRgba  CrmDebayerToRgba.h  g_csDebayerToRgba)
crm_add_hlsl_cs(CSPackRgbaToNv12 CrmPackRgbaToNv12.h g_csPackRgbaToNv12)
crm_add_hlsl_cs(CSPackRgbaToP010 CrmPackRgbaToP010.h g_csPackRgbaToP010)

add_custom_target(CRMShaders DEPENDS
    "${CRM_SHADER_GEN_DIR}/CrmDebayerToRgba.h"
    "${CRM_SHADER_GEN_DIR}/CrmPackRgbaToNv12.h"
    "${CRM_SHADER_GEN_DIR}/CrmPackRgbaToP010.h"
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CRM_STATIC_CRT_TOOLS "Link CLI and installer tools statically against MSVC CRT" ON)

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
    src/CrmPropertyHandler.cpp
    src/CrmPropertyHandler.h
    src/CrmThumbnailProvider.cpp
    src/CrmThumbnailProvider.h
    src/CrmDemuxer.cpp
    src/CrmDemuxer.h
    src/CrmIsoBmff.h
    src/CrmProbe.cpp
    src/CrmProbe.h
    src/StreamDatastream.cpp
    src/StreamDatastream.h
    src/Registry.cpp
    src/Registry.h
    src/RegUtil.h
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
    propsys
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
    tools/Tools.rc
    src/CrmProbe.cpp
    src/CrmProbe.h
    src/CrmColorEngine.cpp
    src/CrmColorEngine.h
    src/CrmDemuxer.cpp
    src/CrmDemuxer.h
    src/CrmFrameDecoder.cpp
    src/CrmFrameDecoder.h
    src/CrmGpuDebayer.cpp
    src/CrmGpuDebayer.h
    src/CrmColorEngine.cpp
    src/CrmColorEngine.h
    src/CrmIsoBmff.h
    src/StreamDatastream.cpp
    src/StreamDatastream.h
    src/ComUtil.h
    src/Version.h
)

set_target_properties(crm_probe PROPERTIES
    OUTPUT_NAME "crm_probe"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(CRM_STATIC_CRT_TOOLS)
    set_property(TARGET crm_probe PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_compile_definitions(crm_probe PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
    CRM_TOOL_DESC="Canon CRM Cinema RAW Light Diagnostic CLI"
    CRM_TOOL_INTERNAL="crm_probe"
    CRM_TOOL_FILENAME="crm_probe.exe"
)

target_compile_options(crm_probe PRIVATE
    /W4
    /EHsc
    /utf-8
    /openmp
)

target_link_libraries(crm_probe PRIVATE
    LibRaw::LibRaw
    delayimp
    windowscodecs
    ole32
    advapi32
    shlwapi
    psapi
    d3d11
    dxgi
    mfplat
    mfuuid
)

add_dependencies(crm_probe CRMShaders)
target_include_directories(crm_probe PRIVATE "${CRM_SHADER_GEN_DIR}")

target_link_options(crm_probe PRIVATE
    "/DELAYLOAD:libraw.dll"
)

# ----------------------------------------------------------------------------
# test_thumb.exe - Shell IThumbnailProvider & concurrency verification CLI
# ----------------------------------------------------------------------------
add_executable(test_thumb
    tests/cpp/test_thumb.cpp
    tools/Tools.rc
    src/ComUtil.h
    src/Guid.h
    src/Version.h
)

set_target_properties(test_thumb PROPERTIES
    OUTPUT_NAME "test_thumb"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(CRM_STATIC_CRT_TOOLS)
    set_property(TARGET test_thumb PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_compile_definitions(test_thumb PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
    CRM_TOOL_DESC="Canon CRM Shell Thumbnail Verification CLI"
    CRM_TOOL_INTERNAL="test_thumb"
    CRM_TOOL_FILENAME="test_thumb.exe"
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

# ----------------------------------------------------------------------------
# CRMMediaSource.dll - Media Foundation Byte-Stream Handler & Source (.crm)
# ----------------------------------------------------------------------------
add_library(CRMMediaSource SHARED
    src/CrmMediaSourceDll.cpp
    src/CrmMediaSource.cpp
    src/CrmMediaSource.h
    src/CrmColorEngine.cpp
    src/CrmColorEngine.h
    src/CrmDemuxer.cpp
    src/CrmDemuxer.h
    src/CrmIsoBmff.h
    src/MfByteStreamWrapper.h
    src/MediaSourceRegistry.cpp
    src/MediaSourceRegistry.h
    src/RegUtil.h
    src/Guid.h
    src/Version.h
    src/CrmMediaSource.def
    src/CrmMediaSource.rc
)

set_target_properties(CRMMediaSource PROPERTIES
    OUTPUT_NAME "CRMMediaSource"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

target_compile_definitions(CRMMediaSource PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
)

target_compile_options(CRMMediaSource PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(CRMMediaSource PRIVATE
    mfplat
    mfuuid
    mf
    ole32
    advapi32
    shlwapi
)

# ----------------------------------------------------------------------------
# test_mf_source.exe - Media Foundation Source & Demuxer verification CLI
# ----------------------------------------------------------------------------
add_executable(test_mf_source
    tests/cpp/test_mf_source.cpp
    tools/Tools.rc
    src/CrmDemuxer.cpp
    src/CrmDemuxer.h
    src/CrmIsoBmff.h
    src/ComUtil.h
    src/Guid.h
    src/Version.h
)

set_target_properties(test_mf_source PROPERTIES
    OUTPUT_NAME "test_mf_source"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(CRM_STATIC_CRT_TOOLS)
    set_property(TARGET test_mf_source PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_compile_definitions(test_mf_source PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
    CRM_TOOL_DESC="Canon CRM Media Foundation Source Verification CLI"
    CRM_TOOL_INTERNAL="test_mf_source"
    CRM_TOOL_FILENAME="test_mf_source.exe"
)

target_compile_options(test_mf_source PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(test_mf_source PRIVATE
    mfplat
    mfuuid
    mf
    ole32
    advapi32
    shlwapi
)

# ----------------------------------------------------------------------------
# CRMVideoDecoder.dll - Media Foundation CRX Video Decoder MFT (.crm)
# ----------------------------------------------------------------------------
add_library(CRMVideoDecoder SHARED
    src/CrmVideoDecoderDll.cpp
    src/CrmVideoDecoderMft.cpp
    src/CrmVideoDecoderMft.h
    src/CrmFrameDecoder.cpp
    src/CrmFrameDecoder.h
    src/CrmGpuDebayer.cpp
    src/CrmGpuDebayer.h
    src/CrmColorEngine.cpp
    src/CrmColorEngine.h
    src/CrmIsoBmff.h
    src/DllLoadUtil.h
    src/VideoDecoderRegistry.cpp
    src/VideoDecoderRegistry.h
    src/RegUtil.h
    src/Guid.h
    src/Version.h
    src/CrmVideoDecoder.def
    src/CrmVideoDecoder.rc
)

add_dependencies(CRMVideoDecoder CRMShaders)
target_include_directories(CRMVideoDecoder PRIVATE "${CRM_SHADER_GEN_DIR}")

set_target_properties(CRMVideoDecoder PROPERTIES
    OUTPUT_NAME "CRMVideoDecoder"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

target_compile_definitions(CRMVideoDecoder PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
)

target_compile_options(CRMVideoDecoder PRIVATE
    /W4
    /EHsc
    /utf-8
    /openmp
)

target_link_libraries(CRMVideoDecoder PRIVATE
    LibRaw::LibRaw
    delayimp
    mfplat
    mfuuid
    mf
    d3d11
    dxgi
    ole32
    advapi32
)

target_link_options(CRMVideoDecoder PRIVATE
    "/DELAYLOAD:libraw.dll"
)

# ----------------------------------------------------------------------------
# test_mf_decoder.exe - CRMMediaSource -> CRMVideoDecoder MFT pipeline CLI
# ----------------------------------------------------------------------------
add_executable(test_mf_decoder
    tests/cpp/test_mf_decoder.cpp
    tools/Tools.rc
    src/CrmColorEngine.cpp
    src/CrmColorEngine.h
    src/ComUtil.h
    src/Guid.h
    src/Version.h
)

set_target_properties(test_mf_decoder PROPERTIES
    OUTPUT_NAME "test_mf_decoder"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(CRM_STATIC_CRT_TOOLS)
    set_property(TARGET test_mf_decoder PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_compile_definitions(test_mf_decoder PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
    CRM_TOOL_DESC="Canon CRM Video Decoder MFT Verification CLI"
    CRM_TOOL_INTERNAL="test_mf_decoder"
    CRM_TOOL_FILENAME="test_mf_decoder.exe"
)

target_compile_options(test_mf_decoder PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(test_mf_decoder PRIVATE
    windowscodecs
    mfplat
    mfuuid
    mf
    d3d11
    dxgi
    ole32
    advapi32
    shlwapi
)

# ----------------------------------------------------------------------------
# test_mf_playback.exe - Headless IMFMediaSession E2E A/V playback verification
# ----------------------------------------------------------------------------
add_executable(test_mf_playback
    tests/cpp/test_mf_playback.cpp
    tools/Tools.rc
    src/ComUtil.h
    src/Guid.h
    src/Version.h
)

set_target_properties(test_mf_playback PROPERTIES
    OUTPUT_NAME "test_mf_playback"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(CRM_STATIC_CRT_TOOLS)
    set_property(TARGET test_mf_playback PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_compile_definitions(test_mf_playback PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
    CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
    CRM_TOOL_DESC="Canon CRM Media Foundation Session Playback Verification CLI"
    CRM_TOOL_INTERNAL="test_mf_playback"
    CRM_TOOL_FILENAME="test_mf_playback.exe"
)

target_compile_options(test_mf_playback PRIVATE
    /W4
    /EHsc
    /utf-8
)

target_link_libraries(test_mf_playback PRIVATE
    mfplat
    mfuuid
    mf
    propsys
    ole32
    oleaut32
    advapi32
    shlwapi
)

# ----------------------------------------------------------------------------
# Install.exe & Uninstall.exe - Native one-click GUI installers (admin or per-user)
# ----------------------------------------------------------------------------
foreach(_app IN ITEMS Install Uninstall)
    if(_app STREQUAL "Install")
        set(_src tools/install_app.cpp)
        set(_desc "Canon CRM Cinema RAW Light Codec Installer")
    else()
        set(_src tools/uninstall_app.cpp)
        set(_desc "Canon CRM Cinema RAW Light Codec Uninstaller")
    endif()

    add_executable(${_app} WIN32
        ${_src}
        tools/SetupUi.cpp
        tools/SetupUi.h
        tools/UninstallCore.h
        tools/Tools.rc
        tools/SetupCommon.h
        src/Guid.h
        src/Version.h
    )
    set_target_properties(${_app} PROPERTIES
        OUTPUT_NAME "${_app}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_compile_definitions(${_app} PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
        CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
        CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
        CRM_TOOL_DESC="${_desc}"
        CRM_TOOL_INTERNAL="${_app}"
        CRM_TOOL_FILENAME="${_app}.exe"
    )
    target_compile_options(${_app} PRIVATE
        /W4
        /EHsc
        /utf-8
    )
    target_link_libraries(${_app} PRIVATE
        ole32
        shell32
        advapi32
        user32
        gdi32
        d2d1
        dwrite
        dwmapi
        windowscodecs
    )
    if(_app STREQUAL "Install")
        target_link_libraries(${_app} PRIVATE urlmon)
    endif()
endforeach()

# ----------------------------------------------------------------------------
# Setup.exe - Self-contained native single-EXE installer (LZMS RCDATA payload)
# ----------------------------------------------------------------------------
set(CRM_PAYLOAD_FILE "" CACHE FILEPATH "Optional path to compressed payload.bin for building Setup.exe")
if(CRM_PAYLOAD_FILE AND EXISTS "${CRM_PAYLOAD_FILE}")
    file(TO_CMAKE_PATH "${CRM_PAYLOAD_FILE}" _CRM_PAYLOAD_CMAKE)
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/SetupPayload.rc.in"
        "${CMAKE_BINARY_DIR}/SetupPayload.rc"
        @ONLY
    )
    set_source_files_properties("${CMAKE_BINARY_DIR}/SetupPayload.rc" PROPERTIES
        OBJECT_DEPENDS "${_CRM_PAYLOAD_CMAKE}"
    )
    add_executable(Setup WIN32
        tools/setup_app.cpp
        tools/SetupUi.cpp
        tools/SetupUi.h
        tools/InstallCore.h
        tools/UninstallCore.h
        tools/Tools.rc
        "${CMAKE_BINARY_DIR}/SetupPayload.rc"
        tools/SetupCommon.h
        src/Guid.h
        src/Version.h
    )
    set_target_properties(Setup PROPERTIES
        OUTPUT_NAME "Setup"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_compile_definitions(Setup PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        CRM_VER_MAJOR=${PROJECT_VERSION_MAJOR}
        CRM_VER_MINOR=${PROJECT_VERSION_MINOR}
        CRM_VER_PATCH=${PROJECT_VERSION_PATCH}
        CRM_TOOL_DESC="Canon CRM Cinema RAW Light Codec Setup"
        CRM_TOOL_INTERNAL="Setup"
        CRM_TOOL_FILENAME="CRMCodec-Setup.exe"
    )
    target_compile_options(Setup PRIVATE
        /W4
        /EHsc
        /utf-8
    )
    target_link_libraries(Setup PRIVATE
        ole32
        shell32
        advapi32
        user32
        gdi32
        d2d1
        dwrite
        dwmapi
        windowscodecs
        urlmon
        cabinet
    )
endif()
