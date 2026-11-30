cmake_minimum_required(VERSION 3.24)
project(Opal VERSION 1.1.0 LANGUAGES CXX RC)  # the app version: shown in Settings, compared for updates

if(NOT MSVC)
  message(FATAL_ERROR "GlassPlayer builds with MSVC (Visual Studio Build Tools).")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "GlassPlayer is 64-bit only. Configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# ---------------------------------------------------------------- dependencies
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.9.zip
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/include.zip
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
# libVLC (headers, import lib, DLLs and plugins) straight from the official NuGet package
FetchContent_Declare(libvlc
  URL https://www.nuget.org/api/v2/package/VideoLAN.LibVLC.Windows/3.0.21
  DOWNLOAD_NAME libvlc.zip
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
# WebView2 SDK (for Spotify's Web Playback SDK)
FetchContent_Declare(webview2
  URL https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40
  DOWNLOAD_NAME webview2.zip
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(imgui nlohmann_json libvlc webview2)

set(VLC_DIR ${libvlc_SOURCE_DIR}/build/x64)

# vlc-cache-gen (same VLC version) builds plugins.dat at build time. Without that cache libVLC
# opens every plugin DLL on each launch: ~9 s before the first song can play, and more RAM.
set(VLC_CACHEGEN ${CMAKE_BINARY_DIR}/vlc-tools/vlc-cache-gen.exe)
if(NOT EXISTS ${VLC_CACHEGEN})
  set(_vlczip ${CMAKE_BINARY_DIR}/vlc-tools/vlc-win64.zip)
  message(STATUS "Downloading vlc-cache-gen (VLC 3.0.21)...")
  file(DOWNLOAD https://download.videolan.org/pub/videolan/vlc/3.0.21/win64/vlc-3.0.21-win64.zip ${_vlczip} STATUS _st)
  file(ARCHIVE_EXTRACT INPUT ${_vlczip} DESTINATION ${CMAKE_BINARY_DIR}/vlc-tools/x PATTERNS "*/vlc-cache-gen.exe")
  file(GLOB_RECURSE _cg ${CMAKE_BINARY_DIR}/vlc-tools/x/*vlc-cache-gen.exe)
  file(COPY ${_cg} DESTINATION ${CMAKE_BINARY_DIR}/vlc-tools)
  file(REMOVE_RECURSE ${CMAKE_BINARY_DIR}/vlc-tools/x)
  file(REMOVE ${_vlczip})
endif()
set(WV2_DIR ${webview2_SOURCE_DIR}/build/native)

add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_USE_WCHAR32 IMGUI_DISABLE_OBSOLETE_FUNCTIONS UNICODE _UNICODE)
target_compile_options(imgui PRIVATE /utf-8)

# ---------------------------------------------------------------- app
add_executable(GlassPlayer WIN32
  src/main.cpp
  src/app.cpp
  src/ui.cpp
  src/audio.cpp
  src/http.cpp
  src/util.cpp
  src/tasks.cpp
  src/textures.cpp
  src/providers.cpp
  src/spotify.cpp
  src/library.cpp
  src/media_controls.cpp
  src/motion_blur.cpp
  src/lyrics.cpp
  src/updater.cpp
  src/app.manifest
  src/app.rc)

target_include_directories(GlassPlayer PRIVATE
  src
  ${nlohmann_json_SOURCE_DIR}/single_include
  ${VLC_DIR}/include
  ${WV2_DIR}/include)

target_compile_definitions(GlassPlayer PRIVATE UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS OPAL_VERSION="${PROJECT_VERSION}")
target_compile_options(GlassPlayer PRIVATE /utf-8 /W3 /EHsc /permissive- /Zc:__cplusplus /bigobj /MP)

target_link_libraries(GlassPlayer PRIVATE
  imgui
  d3d11 dxgi d3dcompiler dwmapi uxtheme winhttp ws2_32 bcrypt crypt32 windowscodecs
  shlwapi shell32 ole32 oleaut32 propsys uuid version windowsapp psapi
  ${VLC_DIR}/libvlc.lib
  ${WV2_DIR}/x64/WebView2LoaderStatic.lib)

# libVLC needs its DLLs and plugins next to the exe
add_custom_command(TARGET GlassPlayer POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VLC_DIR}/libvlc.dll ${VLC_DIR}/libvlccore.dll $<TARGET_FILE_DIR:GlassPlayer>
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${VLC_DIR}/plugins $<TARGET_FILE_DIR:GlassPlayer>/plugins
  # Opal only plays audio: drop video, GUI, visualisation, subtitle and discovery plugins (less to load, less RAM).
  COMMAND ${CMAKE_COMMAND} -E rm -rf
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/video_output $<TARGET_FILE_DIR:GlassPlayer>/plugins/video_filter
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/video_chroma $<TARGET_FILE_DIR:GlassPlayer>/plugins/video_splitter
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/gui $<TARGET_FILE_DIR:GlassPlayer>/plugins/visualization
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/control $<TARGET_FILE_DIR:GlassPlayer>/plugins/services_discovery
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/spu $<TARGET_FILE_DIR:GlassPlayer>/plugins/text_renderer
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/lua $<TARGET_FILE_DIR:GlassPlayer>/plugins/d3d11 $<TARGET_FILE_DIR:GlassPlayer>/plugins/d3d9
    $<TARGET_FILE_DIR:GlassPlayer>/plugins/access_output $<TARGET_FILE_DIR:GlassPlayer>/plugins/mux $<TARGET_FILE_DIR:GlassPlayer>/plugins/stream_out
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VLC_CACHEGEN} $<TARGET_FILE_DIR:GlassPlayer>/vlc-cache-gen.exe
  COMMAND $<TARGET_FILE_DIR:GlassPlayer>/vlc-cache-gen.exe $<TARGET_FILE_DIR:GlassPlayer>/plugins
  COMMAND ${CMAKE_COMMAND} -E rm -f $<TARGET_FILE_DIR:GlassPlayer>/vlc-cache-gen.exe
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/config.example.json $<TARGET_FILE_DIR:GlassPlayer>/config.example.json
  VERBATIM)

set_target_properties(GlassPlayer PROPERTIES OUTPUT_NAME Opal)
