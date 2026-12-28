cmake_minimum_required(VERSION 3.21)

# Release identity: upstream baseline version stays as-is; the app shows the lean date suffix.
# Not CACHE: a cached value in a reused binary dir (CI restores build/release)
# would silently keep the old date after a release bump (audit B P2-B5).
set(WINSHUN_LEAN_DATE "20261226")

project(WinShun
    VERSION 0.87.0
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

# The tests build against the libraries of the plugins that still have sources
# (wsshunsync, wslocalsend, wscapture), so they need those options on; the lean
# set keeps the rest off. Turn the plugins on as well when turning this on.
option(WINSHUN_BUILD_TESTS "Build unit tests (needs every plugin built)" OFF)
option(WINSHUN_ASAN "Build with AddressSanitizer (MSVC), for the tests" OFF)

include(cmake/Download.cmake)
include(cmake/Libarchive.cmake) # winshun_libarchive(): for src/archive-plugin
winshun_configure_mirrors("${CMAKE_BINARY_DIR}/generated/GitHubMirrors.h")

# The display version (VERSION-lean-DATE) lives in a generated header
# included only by main.cpp and the .rc files, not in winshun_options'
# INTERFACE definitions: a date bump must not change every compile
# command and rebuild the world against the CI build cache.
# configure_file leaves the timestamp alone when the content is
# unchanged and updates it when the date moves, so exactly the
# includers rebuild. WINSHUN_LEAN_DATE stays a plain variable (above).
configure_file(cmake/WinShunDisplayVersion.h.in
    "${CMAKE_BINARY_DIR}/generated/WinShunDisplayVersion.h" @ONLY)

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
# For WinShunDisplayVersion.h (main.cpp and the .rc files; the RC rules
# pass include directories the same way they pass definitions).
target_include_directories(winshun_options INTERFACE "${CMAKE_BINARY_DIR}/generated")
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

# ---- the plugins this build has ----
# Upstream builds all twenty. This branch bundles four (archive, capture,
# localsend, tools); sync's source is kept but its option is off and it is
# build-only: turning it on produces WinShunSync.exe and nothing is staged
# or packaged, so using it means assembling a folder with
# src/sync-plugin/package/plugin.json and installing it with Add plugin.
# The rest are not configured, built or packaged at all, which also takes
# most of the build time. Each is still its own option, so bringing one
# back is a line.
option(WINSHUN_PLUGIN_ARCHIVE   "Archive search (winshun.archive)" ON)
option(WINSHUN_PLUGIN_CAPTURE   "Screenshots and recording (winshun.capture)" ON)
option(WINSHUN_PLUGIN_LOCALSEND "LocalSend transfers (winshun.localsend)" ON)
option(WINSHUN_PLUGIN_TOOLS     "Calculator, units, hashes (winshun.tools)" ON)
option(WINSHUN_PLUGIN_SYNC      "Clipboard sync (winshun.sync, build-only, not bundled)" OFF)

add_subdirectory(src/extract)
add_subdirectory(src/core)
add_subdirectory(src/wspipe)
add_subdirectory(src/toolkit)
add_subdirectory(src/plugin)
if(WINSHUN_PLUGIN_TOOLS)
    add_subdirectory(src/tools-plugin)
endif()
if(WINSHUN_PLUGIN_LOCALSEND)
    add_subdirectory(src/localsend-plugin)
endif()
if(WINSHUN_PLUGIN_SYNC)
    add_subdirectory(src/sync-plugin)
endif()
if(WINSHUN_PLUGIN_ARCHIVE)
    add_subdirectory(src/archive-plugin)
endif()
add_subdirectory(src/capture)
if(WINSHUN_PLUGIN_CAPTURE)
    add_subdirectory(src/capture-plugin)
endif()
add_subdirectory(src/app)
add_subdirectory(src/stub)
add_subdirectory(src/service)

# ---- what comes with the build ----
# Staged next to the build's WinShun.exe the way the portable zip lays it out:
# each plugin's folder as it is in the source tree, its program (and DLL,
# licenses) copied in. The app reads <exe dir>\plugins as the bundled folder;
# wsbench --plugin and the tests use these staged copies; build.ps1 -Deploy
# takes the folder into dist\.
#
# There is no plugin library here: the four bundled plugins come with the
# build, staged under plugins\ as the portable zip lays them out. Sync is
# never staged here, even with its option on (build-only, see above).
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
target_link_libraries(wsbench PRIVATE wscore wsextract wsplugin wscapture Qt6::Gui Qt6::Svg psapi winhttp advapi32 wsonnx
    windowsapp iphlpapi) # wsplugin: --plugin; wscapture: --scroll-replay; advapi32: --open-probe; windowsapp, iphlpapi: --switches (the radios)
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

if(WINSHUN_ASAN AND MSVC)
    # Fuzzing the parsers (tools/wsfuzz.cpp) with libFuzzer. They are built
    # into it again, instrumented for coverage, which steers the fuzzing.
    # Document readers too, all but PDF (PDFium is fuzzed upstream).
    add_executable(wsfuzz tools/wsfuzz.cpp
        src/core/ContentIndex.cpp src/core/ContentPattern.cpp src/core/ContentScanner.cpp src/core/FileIndex.cpp src/core/Ntfs.cpp
        src/core/Pinyin.cpp src/core/PinyinTable.cpp src/core/TextUtil.cpp src/core/Win32Util.cpp src/core/Wtf8.cpp
        src/extract/Cfb.cpp src/extract/Chm.cpp src/extract/Doc.cpp src/extract/Epub.cpp src/extract/Extract.cpp src/extract/Markup.cpp src/extract/Mobi.cpp src/extract/Msg.cpp
        src/extract/Mhtml.cpp src/extract/Odf.cpp src/extract/Ooxml.cpp src/extract/Ppt.cpp src/extract/Rtf.cpp src/extract/Sqlite.cpp src/extract/StructImages.cpp src/extract/TextRows.cpp src/extract/Writer.cpp
        src/extract/Xls.cpp src/extract/Xml.cpp src/extract/Zip.cpp)
    target_include_directories(wsfuzz PRIVATE src/core src/extract)
    target_compile_options(wsfuzz PRIVATE /fsanitize=fuzzer)
    target_link_libraries(wsfuzz PRIVATE Qt6::Core winshun_options miniz bcrypt windowscodecs ole32) # bcrypt: grams::fingerprint
endif()

if(WINSHUN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# The .rc files include WinShunDisplayVersion.h; make the dependency
# explicit per directory scope (source-file properties are only visible
# to targets in the same directory, so each rc is mapped to the
# directory of the target that compiles it). cmcldeps may already track
# rc includes; this is the belt to that suspenders, and it must really
# take effect, hence the DIRECTORY scopes. Plugin/test scopes only
# exist when their option added the directory.
set(winshun_display_version_h "${CMAKE_BINARY_DIR}/generated/WinShunDisplayVersion.h")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/app.rc"
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/app"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunExtract.rc"
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/extract"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunPluginHost.rc"
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/plugin"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunSearch.rc"
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/stub"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunService.rc"
    DIRECTORY "${PROJECT_SOURCE_DIR}/src/service"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunMemReport.rc"
    PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
if(WINSHUN_PLUGIN_ARCHIVE)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunArchive.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/src/archive-plugin"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
if(WINSHUN_PLUGIN_CAPTURE)
    set_source_files_properties(
        "${PROJECT_SOURCE_DIR}/resources/WinShunCapture.rc"
        "${PROJECT_SOURCE_DIR}/resources/WinShunCaptureApp.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/src/capture-plugin"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
if(WINSHUN_PLUGIN_LOCALSEND)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunLocalSend.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/src/localsend-plugin"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
if(WINSHUN_PLUGIN_TOOLS)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunTools.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/src/tools-plugin"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
if(WINSHUN_PLUGIN_SYNC)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/WinShunSync.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/src/sync-plugin"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
if(WINSHUN_BUILD_TESTS)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/resources/app.rc"
        DIRECTORY "${PROJECT_SOURCE_DIR}/tests"
        PROPERTIES OBJECT_DEPENDS "${winshun_display_version_h}")
endif()
