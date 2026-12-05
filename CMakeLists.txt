cmake_minimum_required(VERSION 3.21)

project(WinShun
    VERSION 0.64.0
    DESCRIPTION "Fast file, folder and text-content search launcher for Windows"
    LANGUAGES C CXX) # C: miniz

if(NOT WIN32)
    message(FATAL_ERROR "WinShun targets Windows only (it relies on Win32 APIs).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick Sql Svg Network LinguistTools)
qt_standard_project_setup(REQUIRES 6.8)

# The tests build against every plugin's libraries (wsshunsync, wsdevtools,
# wsocrsearch, wslocalmodel), so they need all the options below on; the lean
# set keeps them off. Turn the plugins on as well when turning this on.
option(WINSHUN_BUILD_TESTS "Build unit tests (needs every plugin built)" OFF)
option(WINSHUN_ASAN "Build with AddressSanitizer (MSVC), for the tests" OFF)

include(cmake/Download.cmake)
include(cmake/Libarchive.cmake) # winshun_libarchive(): for src/archive-plugin
winshun_configure_mirrors("${CMAKE_BINARY_DIR}/generated/GitHubMirrors.h")

# Shared compiler settings for every target in the project.
add_library(winshun_options INTERFACE)
target_compile_definitions(winshun_options INTERFACE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00 WINVER=0x0A00
    QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING
    WINSHUN_VERSION="${PROJECT_VERSION}"
    WINSHUN_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    WINSHUN_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    WINSHUN_VERSION_PATCH=${PROJECT_VERSION_PATCH})
if(MSVC)
    target_compile_options(winshun_options INTERFACE
        "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/permissive-;/Zc:__cplusplus>")
    if(WINSHUN_ASAN)
        # The parsers read on-disk data (MFT records, journal records,
        # snapshots): run the tests with every out-of-bounds read caught.
        target_compile_options(winshun_options INTERFACE /fsanitize=address /Zi)
        target_link_options(winshun_options INTERFACE /INCREMENTAL:NO /DEBUG)
    endif()
endif()

# zstd (BSD, third_party/zstd: lib/ of the 1.5.7 release, unchanged).
# Win顺 applies delta updates (src/app/UpdateDelta) with the decompressor
# alone; the compressor goes only into tools/delta and the tests.
file(GLOB zstd_common_sources ${PROJECT_SOURCE_DIR}/third_party/zstd/common/*.c)
file(GLOB zstd_decompress_sources ${PROJECT_SOURCE_DIR}/third_party/zstd/decompress/*.c)
file(GLOB zstd_compress_sources ${PROJECT_SOURCE_DIR}/third_party/zstd/compress/*.c)
add_library(zstd_decompress STATIC ${zstd_common_sources} ${zstd_decompress_sources})
add_library(zstd_full STATIC ${zstd_common_sources} ${zstd_decompress_sources} ${zstd_compress_sources})
foreach(zstd_target zstd_decompress zstd_full)
    target_include_directories(${zstd_target} PUBLIC ${PROJECT_SOURCE_DIR}/third_party/zstd)
    # No assembly (the Huffman decoder's is for GCC/Clang), no threads.
    target_compile_definitions(${zstd_target} PRIVATE ZSTD_DISABLE_ASM)
endforeach()

# ---- the plugins this build has ----
# Upstream builds all twenty. This branch keeps the five that are used; the
# rest are not configured, built or packaged at all, which also takes most of
# the build time. Each is still its own option, so bringing one back is a line.
option(WINSHUN_PLUGIN_ARCHIVE   "Archive search (winshun.archive)" ON)
option(WINSHUN_PLUGIN_CAPTURE   "Screenshots and recording (winshun.capture)" ON)
option(WINSHUN_PLUGIN_LOCALSEND "LocalSend transfers (winshun.localsend)" ON)
option(WINSHUN_PLUGIN_SWITCHES  "System switches (winshun.switches)" OFF)
option(WINSHUN_PLUGIN_TOOLS     "Calculator, units, hashes (winshun.tools)" ON)
option(WINSHUN_PLUGIN_BOOKMARKS "Browser bookmarks (winshun.bookmarks)" OFF)
option(WINSHUN_PLUGIN_BREAK     "Break reminders (winshun.break)" OFF)
option(WINSHUN_PLUGIN_CLOUDBACKUP "Cloud backup (winshun.cloudbackup)" OFF)
option(WINSHUN_PLUGIN_DEVTOOLS  "Developer tools (winshun.devtools)" OFF)
option(WINSHUN_PLUGIN_EXPANDER  "Text expansion (winshun.expander)" OFF)
option(WINSHUN_PLUGIN_EXPLORER_TABS "Explorer tabs (winshun.explorer-tabs)" OFF)
option(WINSHUN_PLUGIN_GESTURES  "Mouse gestures (winshun.gestures)" OFF)
option(WINSHUN_PLUGIN_KILL      "End processes (winshun.kill)" OFF)
option(WINSHUN_PLUGIN_LOCALMODEL "Local models (winshun.localmodel)" OFF)
option(WINSHUN_PLUGIN_OCR_SEARCH "Text in pictures (winshun.ocr-search)" OFF)
option(WINSHUN_PLUGIN_SEMANTIC  "Meaning search (winshun.semantic)" OFF)
option(WINSHUN_PLUGIN_SYNC      "Clipboard sync (winshun.sync)" OFF)
option(WINSHUN_PLUGIN_TOPMOST   "Always on top (winshun.topmost)" OFF)
option(WINSHUN_PLUGIN_TRANSLATE "Translation (winshun.translate)" OFF)
option(WINSHUN_PLUGIN_WEB       "Web search (winshun.web)" OFF)

add_subdirectory(src/extract)
add_subdirectory(src/core)
add_subdirectory(src/wspipe)
add_subdirectory(src/toolkit)
add_subdirectory(src/mcp)
add_subdirectory(src/plugin)
add_subdirectory(src/cli) # ws.exe; sets WS_CLI_SOURCES for tst_cli
if(WINSHUN_PLUGIN_TOOLS)
    add_subdirectory(src/tools-plugin)
endif()
if(WINSHUN_PLUGIN_KILL)
    add_subdirectory(src/kill-plugin)
endif()
if(WINSHUN_PLUGIN_SEMANTIC)
    add_subdirectory(src/semantic-plugin)
endif()
if(WINSHUN_PLUGIN_LOCALSEND)
    add_subdirectory(src/localsend-plugin)
endif()
if(WINSHUN_PLUGIN_SYNC)
    add_subdirectory(src/sync-plugin)
endif()
if(WINSHUN_PLUGIN_BREAK)
    add_subdirectory(src/break-plugin)
endif()
if(WINSHUN_PLUGIN_EXPLORER_TABS)
    add_subdirectory(src/explorer-tabs-plugin)
endif()
if(WINSHUN_PLUGIN_GESTURES)
    add_subdirectory(src/gestures-plugin)
endif()
if(WINSHUN_PLUGIN_EXPANDER)
    add_subdirectory(src/expander-plugin)
endif()
if(WINSHUN_PLUGIN_TOPMOST)
    add_subdirectory(src/topmost-plugin)
endif()
if(WINSHUN_PLUGIN_ARCHIVE)
    add_subdirectory(src/archive-plugin)
endif()
if(WINSHUN_PLUGIN_SWITCHES)
    add_subdirectory(src/switches-plugin)
endif()
if(WINSHUN_PLUGIN_BOOKMARKS)
    add_subdirectory(src/bookmarks-plugin)
endif()
if(WINSHUN_PLUGIN_TRANSLATE)
    add_subdirectory(src/translate-plugin)
endif()
if(WINSHUN_PLUGIN_LOCALMODEL)
    add_subdirectory(src/localmodel-plugin) # sets WS_LLAMA_FILES: llama.cpp's runtime for the package
endif()
if(WINSHUN_PLUGIN_CLOUDBACKUP)
    add_subdirectory(src/cloudbackup-plugin)
endif()
add_subdirectory(src/capture)
if(WINSHUN_PLUGIN_CAPTURE)
    add_subdirectory(src/capture-plugin)
endif()
if(WINSHUN_PLUGIN_OCR_SEARCH)
    add_subdirectory(src/ocr-search-plugin)
endif()
if(WINSHUN_PLUGIN_DEVTOOLS)
    add_subdirectory(src/devtools-plugin)
endif()
add_subdirectory(src/app)
add_subdirectory(src/stub)
add_subdirectory(src/service)
add_subdirectory(src/updater)

# ---- what comes with the build ----
# Staged next to the build's WinShun.exe the way the installer lays it out:
# each plugin's folder as it is in the source tree, its program (and DLL,
# licenses) copied in. The app reads <exe dir>\plugins as the bundled folder;
# wsbench --plugin and the tests use these staged copies; build.ps1 -Deploy
# takes the folder into dist\.
#
# The library plugins (the ones upstream leaves for 设置 › 插件 › 插件库) are
# not built at all here: the five above come with the build, so archive,
# localsend and capture are here rather than in library-plugins\.
set(bundled_plugins_dir "${CMAKE_BINARY_DIR}/plugins")
add_custom_target(bundled_clean
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${bundled_plugins_dir}"
    COMMENT "Clearing ${bundled_plugins_dir}")
add_custom_target(bundled_plugins ALL)
add_dependencies(bundled_plugins bundled_clean)

if(WINSHUN_PLUGIN_TOOLS)
    add_custom_target(bundled_tools
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/plugins/winshun.tools" "${bundled_plugins_dir}/winshun.tools"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunTools>" "${bundled_plugins_dir}/winshun.tools/WinShunTools.exe"
        DEPENDS WinShunTools bundled_clean
        COMMENT "Staging winshun.tools"
        VERBATIM)
    add_dependencies(bundled_plugins bundled_tools)
endif()

if(WINSHUN_PLUGIN_SWITCHES)
    add_custom_target(bundled_switches
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/src/switches-plugin/package" "${bundled_plugins_dir}/winshun.switches"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunSwitches>" "${bundled_plugins_dir}/winshun.switches/WinShunSwitches.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunSwitchesApp>" "${bundled_plugins_dir}/winshun.switches/WinShunSwitchesApp.dll"
        DEPENDS WinShunSwitches WinShunSwitchesApp bundled_clean
        COMMENT "Staging winshun.switches"
        VERBATIM)
    add_dependencies(bundled_plugins bundled_switches)
endif()

if(WINSHUN_PLUGIN_LOCALSEND)
    add_custom_target(bundled_localsend
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/src/localsend-plugin/package" "${bundled_plugins_dir}/winshun.localsend"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunLocalSend>" "${bundled_plugins_dir}/winshun.localsend/WinShunLocalSend.exe"
        DEPENDS WinShunLocalSend bundled_clean
        COMMENT "Staging winshun.localsend"
        VERBATIM)
    add_dependencies(bundled_plugins bundled_localsend)
endif()

if(WINSHUN_PLUGIN_ARCHIVE)
    # list_files (the plugin's tool the archive search lists with) is not in
    # older hosts: the manifest names at least the version it is built with.
    set(archive_plugin_source "${PROJECT_SOURCE_DIR}/src/archive-plugin/package/plugin.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${archive_plugin_source}")
    file(READ "${archive_plugin_source}" archive_plugin_manifest)
    string(JSON archive_plugin_manifest SET "${archive_plugin_manifest}" minWinShun "\"${PROJECT_VERSION}\"")
    set(ARCHIVE_PLUGIN_MANIFEST "${CMAKE_BINARY_DIR}/generated/archive-plugin.json")
    file(GENERATE OUTPUT "${ARCHIVE_PLUGIN_MANIFEST}" CONTENT "${archive_plugin_manifest}\n")
    list(GET WS_LIBARCHIVE_LICENSES 0 archive_license_libarchive)
    list(GET WS_LIBARCHIVE_LICENSES 1 archive_license_xz)
    list(GET WS_LIBARCHIVE_LICENSES 2 archive_license_zlib)
    add_custom_target(bundled_archive
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/src/archive-plugin/package" "${bundled_plugins_dir}/winshun.archive"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ARCHIVE_PLUGIN_MANIFEST}" "${bundled_plugins_dir}/winshun.archive/plugin.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunArchive>" "${bundled_plugins_dir}/winshun.archive/WinShunArchive.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${archive_license_libarchive}" "${bundled_plugins_dir}/winshun.archive/licenses/libarchive.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${archive_license_xz}" "${bundled_plugins_dir}/winshun.archive/licenses/xz.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${archive_license_zlib}" "${bundled_plugins_dir}/winshun.archive/licenses/zlib.txt"
        DEPENDS WinShunArchive bundled_clean
        COMMENT "Staging winshun.archive"
        VERBATIM)
    add_dependencies(bundled_plugins bundled_archive)
endif()

if(WINSHUN_PLUGIN_CAPTURE)
    add_custom_target(bundled_capture
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/src/capture-plugin/package" "${bundled_plugins_dir}/winshun.capture"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunCapture>" "${bundled_plugins_dir}/winshun.capture/WinShunCapture.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WinShunCaptureApp>" "${bundled_plugins_dir}/winshun.capture/WinShunCaptureApp.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/zxing-cpp/LICENSE" "${bundled_plugins_dir}/winshun.capture/licenses/zxing-cpp.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/miniz/LICENSE" "${bundled_plugins_dir}/winshun.capture/licenses/miniz.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/microtex/LICENSE" "${bundled_plugins_dir}/winshun.capture/licenses/microtex.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/microtex/res/GUST-FONT-LICENSE.txt" "${bundled_plugins_dir}/winshun.capture/licenses/latinmodern-math.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WS_TABLE_MODEL}" "${bundled_plugins_dir}/winshun.capture/table/slanet-plus.onnx"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/ppocr/LICENSE" "${bundled_plugins_dir}/winshun.capture/licenses/paddleocr.txt"
        DEPENDS WinShunCapture WinShunCaptureApp bundled_clean
        COMMENT "Staging winshun.capture"
        VERBATIM)
    add_dependencies(bundled_plugins bundled_capture)
endif()

install(DIRECTORY "${bundled_plugins_dir}/" DESTINATION plugins)

# Developer tool: index memory and search timings on the real snapshot.
qt_add_executable(wsbench tools/wsbench.cpp src/app/Settings.cpp src/app/platform/IniStore.cpp
    src/app/SiteIconImage.cpp src/app/SvgIcon.cpp src/app/platform/Http.cpp src/app/platform/SiteIcons.cpp # --site-icon, --suggest
    src/app/platform/RegistryWatch.cpp src/app/platform/SettingBroadcast.cpp src/switches-plugin/platform/SwitchAudio.cpp
    src/switches-plugin/platform/SwitchExplorer.cpp src/switches-plugin/platform/SwitchKeepAwake.cpp src/switches-plugin/platform/SwitchRadios.cpp
    src/switches-plugin/platform/SwitchTheme.cpp src/switches-plugin/platform/SystemSwitches.cpp
    src/switches-plugin/platform/LidOverride.cpp # --switches
    src/app/platform/PaddleOcr.cpp src/app/platform/OcrTable.cpp src/app/platform/OcrFiles.cpp) # --ocr
target_include_directories(wsbench PRIVATE src/app src/app/platform ${PROJECT_SOURCE_DIR}/src/switches-plugin) # Settings: the user's crawl rules for --sync
target_link_libraries(wsbench PRIVATE wscore wsextract wsmcp wsplugin wscapture Qt6::Gui Qt6::Svg psapi winhttp advapi32 wsonnx
    windowsapp iphlpapi) # wsmcp: --mcp-host; wsplugin: --plugin; wscapture: --scroll-replay; advapi32: --open-probe; windowsapp, iphlpapi: --switches (the radios)
add_dependencies(wsbench WinShunPluginHost bundled_plugins) # --plugin starts it from next to wsbench, with the bundled plugins beside it
set_target_properties(wsbench PROPERTIES WIN32_EXECUTABLE OFF)

# Plugin system, stage 0 (tools/plugin-probe.cpp): starts itself every way a
# plugin process could be started and reports what each child gets (token,
# job, mitigations, stdio, timings). Plain Win32 with the C runtime linked
# in, no Qt: its own start is what it times. Runs as the invoker (the
# linker's default manifest): its parent role is run elevated and not.
add_executable(plugin-probe tools/plugin-probe.cpp)
target_link_libraries(plugin-probe PRIVATE winshun_options advapi32 userenv user32 mpr)
set_target_properties(plugin-probe PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Screen capture, stage 0 (docs/design-capture.md, section 6). capture-probe
# times BitBlt and Windows.Graphics.Capture (C++/WinRT from the Windows SDK,
# as in platform/TextRecognizer.cpp), reads HDR state, and tries the Start
# menu and PrtScn cases; no Qt, so the timings are the capture paths' own.
# capture-probe-qt measures the overlay and pin windows with WinShun's own
# Qt Quick setup. Run it with Qt's bin folder on PATH.
add_executable(capture-probe tools/capture-probe.cpp)
target_link_libraries(capture-probe PRIVATE winshun_options windowsapp d3d11 dxgi dwmapi windowscodecs user32 gdi32 advapi32 ole32)
set_target_properties(capture-probe PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Memory report a user runs on their own machine (tools/memreport/README.md).
# One exe with the C runtime and miniz built in, no Qt: it runs beside any
# installed Win顺 version and is sent on its own, not installed.
add_executable(WinShunMemReport tools/memreport/memreport.cpp ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz.c
    ${PROJECT_SOURCE_DIR}/resources/WinShunMemReport.rc)
target_include_directories(WinShunMemReport PRIVATE ${PROJECT_SOURCE_DIR}/third_party/miniz)
target_compile_definitions(WinShunMemReport PRIVATE MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_link_libraries(WinShunMemReport PRIVATE winshun_options advapi32 ole32 pdh psapi shell32 user32 version wevtapi)
set_target_properties(WinShunMemReport PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# What reading the clipboard history's pictures does on a user's PC
# (tools/ocrtest/README.md): their pictures and OCR component, each reading
# watched from outside. Qt beside it, deployed by scripts/ocrtest.ps1; its
# own symbols kept, for the dumps it brings back.
qt_add_executable(WinShunOcrTest tools/ocrtest/ocrtest.cpp
    src/app/platform/PaddleOcr.cpp src/app/platform/OcrTable.cpp src/app/platform/OcrFiles.cpp
    src/app/platform/CrashRecord.cpp src/app/platform/CodeAddress.cpp)
target_include_directories(WinShunOcrTest PRIVATE ${PROJECT_SOURCE_DIR}/src/app ${PROJECT_SOURCE_DIR}/src/app/platform)
# kernel32 and user32 ahead of wscapture's windowsapp umbrella: the console
# calls come from kernel32 itself, not API sets an older Windows 10 may lack.
target_link_libraries(WinShunOcrTest PRIVATE kernel32 user32 winshun_options wscapture miniz Qt6::Gui Qt6::Sql
    wsonnx dbghelp psapi shell32 ole32 version advapi32)
target_compile_options(WinShunOcrTest PRIVATE /Z7)
target_link_options(WinShunOcrTest PRIVATE /DEBUG /OPT:REF /OPT:ICF)
set_target_properties(WinShunOcrTest PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
qt_add_resources(WinShunOcrTest "ocrtest" PREFIX /ocrtest BASE ${PROJECT_SOURCE_DIR}
    FILES resources/ocr/package.json docs/images/clipboard.jpg)

qt_add_executable(recording-probe tools/recording-probe.cpp src/app/platform/KeyListener.cpp)
target_include_directories(recording-probe PRIVATE ${PROJECT_SOURCE_DIR}/src/app)
target_link_libraries(recording-probe PRIVATE wscapture wscore Qt6::Gui shcore)
set_target_properties(recording-probe PROPERTIES WIN32_EXECUTABLE OFF QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
qt_add_executable(capture-probe-qt tools/capture-probe-qt.cpp)
target_link_libraries(capture-probe-qt PRIVATE winshun_options Qt6::Gui Qt6::Qml Qt6::Quick dwmapi dxgi psapi user32 gdi32)
# Neither probe loads QML imports: no scan (it would walk the whole source tree).
set_target_properties(capture-probe-qt PROPERTIES WIN32_EXECUTABLE OFF QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
# Long screenshot, stage 6 (docs/design-capture-roadmap.md, 2.4): leaving our
# own windows out of the capture, posted wheel messages in real programs, and
# the frame rate while a page scrolls. Run it with Qt's bin folder on PATH.
qt_add_executable(scroll-probe tools/scroll-probe.cpp)
target_link_libraries(scroll-probe PRIVATE winshun_options Qt6::Gui Qt6::Quick windowsapp d3d11 dxgi dwmapi user32 gdi32 advapi32)
set_target_properties(scroll-probe PROPERTIES WIN32_EXECUTABLE OFF QT_QML_MODULE_NO_IMPORT_SCAN TRUE)

# Delta update packages (src/app/UpdateDelta.h), made and checked by
# scripts/release.ps1: WinShunDelta make / apply / line. Not deployed.
qt_add_executable(WinShunDelta tools/delta/main.cpp src/app/UpdateDelta.cpp src/app/UpdateDeltaMake.cpp
    src/app/UpdatePackage.cpp src/app/platform/IniStore.cpp src/app/platform/Http.cpp)
target_include_directories(WinShunDelta PRIVATE src/app src/core)
target_link_libraries(WinShunDelta PRIVATE wscore miniz zstd_full version winhttp ws2_32)
set_target_properties(WinShunDelta PROPERTIES WIN32_EXECUTABLE OFF QT_QML_MODULE_NO_IMPORT_SCAN TRUE)

if(WINSHUN_ASAN AND MSVC)
    # Fuzzing the parsers (tools/wsfuzz.cpp) with libFuzzer. They are built
    # into it again, instrumented for coverage, which steers the fuzzing.
    # Document readers too, all but PDF (PDFium is fuzzed upstream).
    add_executable(wsfuzz tools/wsfuzz.cpp
        src/core/ContentIndex.cpp src/core/ContentPattern.cpp src/core/ContentScanner.cpp src/core/FileIndex.cpp src/core/Ntfs.cpp
        src/core/Pinyin.cpp src/core/PinyinTable.cpp src/core/TextUtil.cpp src/core/Win32Util.cpp src/core/Wtf8.cpp
        src/extract/Cfb.cpp src/extract/Doc.cpp src/extract/Extract.cpp src/extract/Markup.cpp src/extract/Ooxml.cpp
        src/extract/Ppt.cpp src/extract/Writer.cpp src/extract/Xls.cpp src/extract/Xml.cpp src/extract/Zip.cpp)
    target_include_directories(wsfuzz PRIVATE src/core src/extract)
    target_compile_options(wsfuzz PRIVATE /fsanitize=fuzzer)
    target_link_libraries(wsfuzz PRIVATE Qt6::Core winshun_options miniz bcrypt) # bcrypt: grams::fingerprint
endif()

if(WINSHUN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
