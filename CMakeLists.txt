cmake_minimum_required(VERSION 3.24)
project(Aswain VERSION 1.4.8.8 LANGUAGES C CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SOUNDLINE_ENABLE_DJ_MIX "Enable dual-deck DJ Mix studio tab" OFF)

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    add_compile_options(/W4 /utf-8 /permissive- /EHsc)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -fms-extensions)
endif()

include(FetchContent)
include(CTest)

# nlohmann_json (JSON parsing & serialization)
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

# miniaudio (WASAPI output, resampling, MP3/WAV/FLAC decoding)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(
    miniaudio
    URL https://github.com/mackron/miniaudio/archive/refs/tags/0.11.26.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_Populate(miniaudio)

# Microsoft.Web.WebView2 NuGet package (headers + WebView2LoaderStatic.lib)
set(WEBVIEW2_VERSION "1.0.4370.26")
set(WEBVIEW2_DIR "${CMAKE_BINARY_DIR}/_deps/webview2")
set(WEBVIEW2_NUPKG "${CMAKE_BINARY_DIR}/_deps/webview2.zip")
if(NOT EXISTS "${WEBVIEW2_DIR}/build/native/include/WebView2.h")
    file(MAKE_DIRECTORY "${WEBVIEW2_DIR}")
    message(STATUS "Downloading Microsoft.Web.WebView2 ${WEBVIEW2_VERSION}...")
    file(DOWNLOAD
        "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${WEBVIEW2_VERSION}/microsoft.web.webview2.${WEBVIEW2_VERSION}.nupkg"
        "${WEBVIEW2_NUPKG}"
        SHOW_PROGRESS
        STATUS WV2_DL_STATUS
    )
    list(GET WV2_DL_STATUS 0 WV2_DL_CODE)
    if(NOT WV2_DL_CODE EQUAL 0)
        message(FATAL_ERROR "Failed to download Microsoft.Web.WebView2: ${WV2_DL_STATUS}")
    endif()
    file(ARCHIVE_EXTRACT INPUT "${WEBVIEW2_NUPKG}" DESTINATION "${WEBVIEW2_DIR}")
endif()

add_library(webview2_sdk INTERFACE)
target_include_directories(webview2_sdk INTERFACE
    "${WEBVIEW2_DIR}/build/native/include"
)
if(MSVC)
    target_link_libraries(webview2_sdk INTERFACE
        "${WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    )
endif()

# Shared core / platform / soundcloud / audio library
add_library(our_core STATIC
    src/core/JsonModels.cpp
    src/core/PlaybackQueue.cpp
    src/core/Settings.cpp
    src/core/DiskCache.cpp
    src/platform/PlatformPaths.cpp
    src/platform/Hotkeys.cpp
    src/platform/DiscordRpc.cpp
    src/platform/SmtcController.cpp
    src/soundcloud/HttpClient.cpp
    src/soundcloud/RuBypassProxy.cpp
    src/soundcloud/HlsParser.cpp
    src/soundcloud/SessionStore.cpp
    src/soundcloud/SoundCloudClient.cpp
    src/lyrics/Lyrics.cpp
    src/audio/MiniaudioImpl.cpp
    src/audio/AudioDsp.cpp
    src/audio/TempoStretcher.cpp
    src/audio/StreamDecoder.cpp
    src/audio/AudioEngine.cpp
)

target_include_directories(our_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${miniaudio_SOURCE_DIR}"
)

if(SOUNDLINE_ENABLE_DJ_MIX)
    target_compile_definitions(our_core PUBLIC SOUNDLINE_ENABLE_DJ_MIX=1)
endif()

target_link_libraries(our_core PUBLIC
    nlohmann_json::nlohmann_json
    winhttp
    ws2_32
    mfplat
    mfreadwrite
    mfuuid
    shlwapi
    ole32
    dwmapi
    uxtheme
    shell32
    advapi32
    runtimeobject
)

# Main Windows desktop application
set_source_files_properties(resources/app.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/index.html;${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/styles.css;${CMAKE_CURRENT_SOURCE_DIR}/resources/ui/app.js"
)
add_executable(Aswain WIN32
    src/main.cpp
    src/ui/AppController.cpp
    src/ui/WebViewHost.cpp
    resources/app.rc
    resources/app.manifest
)

target_compile_definitions(Aswain PRIVATE ASWAIN_VERSION="${PROJECT_VERSION}")

target_include_directories(Aswain PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    "${WEBVIEW2_DIR}/build/native/x64"
)

target_link_libraries(Aswain PRIVATE
    our_core
    webview2_sdk
    user32
    gdi32
    comctl32
)

set_target_properties(Aswain PROPERTIES
    OUTPUT_NAME "Aswain"
)

if(MSVC)
    set_target_properties(Aswain PROPERTIES
        LINK_FLAGS "/SUBSYSTEM:WINDOWS"
    )
else()
    target_link_options(Aswain PRIVATE -mwindows -municode -static)
endif()

# Copy the ready-to-run Release binary into builds/
add_custom_command(TARGET Aswain POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/builds"
    COMMAND "${CMAKE_COMMAND}" -E $<IF:$<CONFIG:Release>,copy_if_different,true>
        "$<TARGET_FILE:Aswain>"
        "${CMAKE_CURRENT_SOURCE_DIR}/builds/Aswain.exe"
    VERBATIM
)

# Unit tests
if(BUILD_TESTING)
    add_executable(our_tests
        tests/CoreTests.cpp
    )
    target_link_libraries(our_tests PRIVATE our_core)
    if(NOT MSVC)
        target_link_options(our_tests PRIVATE -static)
    endif()
    add_test(NAME CoreTests COMMAND our_tests)
endif()
