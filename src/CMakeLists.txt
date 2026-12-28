cmake_minimum_required(VERSION 3.21)

# MSVC static runtime for release builds (dynamic Qt in Debug needs dynamic CRT)
cmake_policy(SET CMP0091 NEW)
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# The version lives in the VERSION file at the repository root and is the
# single source of truth: the release scripts and the browser build read the
# same file, so none of them can drift from the executable.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" ECAT_VERSION LIMIT_COUNT 1)
string(STRIP "${ECAT_VERSION}" ECAT_VERSION)
# A pre-release carries a suffix after the three numbers (4.3.2b1, 4.3.2-rc1).
# project() takes numbers only, so it gets those; the whole string goes into
# PROJECT_VERSION of globals.h through ECAT_VERSION.
if(NOT ECAT_VERSION MATCHES "^([0-9]+\\.[0-9]+\\.[0-9]+)([-+.]?[0-9A-Za-z.]*)$")
    message(FATAL_ERROR "Cannot read the project version from ../VERSION: '${ECAT_VERSION}'")
endif()
set(ECAT_VERSION_NUMBER "${CMAKE_MATCH_1}")
# Without this a version bump would not trigger a reconfigure, and the number
# compiled into globals.h would stay behind the one the release scripts use.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")

project(eCat3 VERSION ${ECAT_VERSION_NUMBER} LANGUAGES C CXX)

# Build variants. The windowed executable is what everyone gets by default;
# the console one is a second target built from the same emulator sources and
# links no Qt at all, so it also configures on a machine without Qt.
option(ENABLE_GUI      "Build the windowed executable" ON)
option(ENABLE_HEADLESS "Build the console executable without a GUI" OFF)

option(ENABLE_SELFTEST "Build the standalone emulator checks" ${ENABLE_HEADLESS})

if(NOT ENABLE_GUI AND NOT ENABLE_HEADLESS AND NOT ENABLE_SELFTEST)
    message(FATAL_ERROR "Nothing to build: enable ENABLE_GUI, ENABLE_HEADLESS or ENABLE_SELFTEST")
endif()

if((ENABLE_HEADLESS OR ENABLE_SELFTEST) AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
                   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9")
    # It needs <filesystem> for the ini backend and std::thread for the timing
    message(FATAL_ERROR "The console targets require a C++17 toolchain, this one is too old")
endif()

if(ENABLE_GUI)
    find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets LinguistTools)
    find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets LinguistTools)
    # Optional: the on-screen keyboard draws an SVG through QSvgRenderer. A kit
    # built without the qtsvg module (a static Qt configured with -submodules
    # that leaves it out, see docs/BUILD.md) simply goes without the keyboard.
    find_package(Qt${QT_VERSION_MAJOR} QUIET COMPONENTS Svg)
endif()

# The renderer of the windowed build: exactly one. The sources pick the first
# one defined with #ifdef chains, so two of them used to build silently with
# the wrong one, and none failed deep inside mainwindow.cpp
option(RENDERER_SDL2   "Build with the SDL2 renderer" OFF)
option(RENDERER_QT     "Build with the Qt software renderer" OFF)
option(RENDERER_OPENGL "Build with the OpenGL renderer" OFF)
if(ENABLE_GUI)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT RENDERER_SDL2 AND NOT RENDERER_QT AND NOT RENDERER_OPENGL)
        # A debug kit of the IDE names none: OpenGL with Qt 6 (Win 10+, Linux,
        # macOS 64 bits), SDL2 with Qt 5 (Win 7+ 32 bits). Set as normal
        # variables, so a renderer given later on the command line still wins
        if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
            set(RENDERER_OPENGL ON)
        else()
            set(RENDERER_SDL2 ON)
        endif()
    endif()
    set(ECAT_RENDERERS "")
    foreach(_r SDL2 QT OPENGL)
        if(RENDERER_${_r})
            list(APPEND ECAT_RENDERERS ${_r})
            add_compile_definitions(RENDERER_${_r})
        endif()
    endforeach()
    list(LENGTH ECAT_RENDERERS _count)
    if(NOT _count EQUAL 1)
        message(FATAL_ERROR "The windowed build needs exactly one renderer, got '${ECAT_RENDERERS}': "
                            "pass one of -DRENDERER_OPENGL=1, -DRENDERER_SDL2=1, -DRENDERER_QT=1 "
                            "(and clear the others from the cache of a reused build directory)")
    endif()
    if(RENDERER_OPENGL AND QT_VERSION_MAJOR LESS 6)
        # GLWidget is built on QOpenGLWidget from the OpenGLWidgets module of Qt 6
        message(FATAL_ERROR "RENDERER_OPENGL needs Qt 6, this kit is Qt ${QT_VERSION}")
    endif()
    message(STATUS "Renderer: ${ECAT_RENDERERS}")
endif()

IF(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(EXTERNAL_Z80 0)
    set(CPU_STOPPED 0)
ENDIF()

# CMake globals & options

# Only the windowed build has anything to generate. Left on without Qt, AUTOGEN
# warns for every target that it cannot find a Qt version, which in a console
# only build (no find_package(Qt) at all) is pure noise in the log
if(ENABLE_GUI)
    set(CMAKE_AUTOUIC ON)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
endif()

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# mini-ini requires C++17 (<filesystem>); enabled for Qt 5.15+ with GCC 9+ or non-GCC compilers
if(QT_VERSION VERSION_GREATER_EQUAL "5.15" OR NOT ENABLE_GUI)
    if(NOT (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9"))
        add_compile_definitions(USE_MINI_INI)
        # A variable as well: add_compile_definitions() creates none, so the
        # if(USE_MINI_INI) below never held and ini_wrapper.cpp was not given
        # C++17 - Qt 6 raises the whole target to it, Qt 5.15 does not
        set(USE_MINI_INI ON)
    endif()
endif()

# Threading compatibility for old MinGW (4.9.2)
option(FORCE_QT_THREADING "Force QThread-based threading (for old MinGW)" OFF)
option(FORCE_STD_THREADING "Force std::thread even on old MinGW" OFF)
option(UPDATE_TRANSLATIONS "Run lupdate to update .ts files on each build" OFF)
if(FORCE_QT_THREADING)
    add_compile_definitions(FORCE_QT_THREADING)
endif()
if(FORCE_STD_THREADING)
    add_compile_definitions(FORCE_STD_THREADING)
endif()

set(CMAKE_INCLUDE_CURRENT_DIR ON)

if(QT_VERSION_MAJOR EQUAL 6 AND RENDERER_OPENGL)
    find_package(Qt6 REQUIRED COMPONENTS OpenGLWidgets)
    set(OPENGL_FILES
        renderers/renderer_opengl.h
        renderers/GLWidget.cpp renderers/GLWidget.h
    )
endif()

# External control over stdin/stdout. Without the option not a single file of
# the feature is compiled: the sources below are simply not added to the target
option(ENABLE_MCP "Build the MCP server (external control over stdin/stdout)" OFF)
if(ENABLE_MCP)
    set(MCP_FILES
        mcp/mcp_server.cpp   mcp/mcp_server.h
        mcp/mcp_session.cpp  mcp/mcp_session.h
        libs/picojson/picojson.h
    )
    # The bridge marshals to the GUI thread, so it belongs to the windowed
    # target only: the console build calls the session straight from main()
    set(MCP_GUI_FILES
        mcp_bridge.cpp       mcp_bridge.h
    )
    add_compile_definitions(ENABLE_MCP)
    # The MCP server drives the emulator while the GUI thread runs the event
    # loop; only the OpenGL renderer is supported in that combination
    if(ENABLE_GUI AND NOT RENDERER_OPENGL)
        message(FATAL_ERROR "ENABLE_MCP with a GUI build requires -DRENDERER_OPENGL=1")
    endif()
endif()

# Audio backend: miniaudio by default, SDL2 optional
option(USE_SDL_AUDIO "Use SDL2 for audio instead of miniaudio" OFF)
if(USE_SDL_AUDIO)
    add_compile_definitions(USE_SDL_AUDIO)
endif()

# SDL2 is only required when using SDL2 renderer or SDL2 audio
if(RENDERER_SDL2 OR USE_SDL_AUDIO)
    # For Windows, path to SDL should be added to CMAKE_PREFIX_PATH global environment variable
    # WIN32_EXECUTABLE selects the subsystem per target. SDL's MinGW package
    # would otherwise pass -mwindows to the console executables too.
    set(SDL2_NO_MWINDOWS ON)
    find_package(SDL2 REQUIRED)
endif()

set(ENABLE_DSK_TOOLS OFF CACHE BOOL "Disable command line tools from the library")
set(CMAKE_INCLUDE_CURRENT_DIR OFF)
# Only dsk_tools_core (helpers and track decoders) is linked: EXCLUDE_FROM_ALL keeps the
# loaders, file systems and viewers of the full library out of the build
add_subdirectory(${CMAKE_SOURCE_DIR}/libs/dsk_tools/ EXCLUDE_FROM_ALL)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# Translations

set(SUPPORTED_LANGUAGES ru en bg)
set(TS_FILES
    ${CMAKE_SOURCE_DIR}/translations/en_us.ts
    ${CMAKE_SOURCE_DIR}/translations/ru_ru.ts
    ${CMAKE_SOURCE_DIR}/translations/bg_bg.ts
)

# Source files

if(USE_MINI_INI AND NOT MSVC)
    # GCC/Clang syntax; MSVC builds are Qt 6, which sets C++17 for the target
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/libs/ini_wrapper.cpp PROPERTIES COMPILE_FLAGS "-std=c++17")
endif()

# The emulator itself: Qt free, shared by the windowed and the console targets
# here and by the browser build. The list lives in emulator_sources.cmake so
# that a file added to the core reaches all three
include(${CMAKE_CURRENT_SOURCE_DIR}/emulator_sources.cmake)
set(EMULATOR_SOURCES
    ${ECAT_CORE_SOURCES}
    ${MCP_FILES}
)

# Everything that needs Qt. The documentation and the assembler test sources
# are listed so that they show up in the IDE.
set(GUI_SOURCES
    ../README.md
    ../docs/BUILD.md
    ../docs/MANUAL.md
    ../docs/DEBUGGER.md
    ../docs/CONFIG.md
    ../docs/SCRIPTING.md
    ../docs/HISTORY.md
    ../docs/MCP.md

    main.cpp
    mainwindow.cpp mainwindow.h mainwindow.ui
    qt_utils.cpp qt_utils.h

    dialogs/numfmt.h
    dialogs/aboutdlg.ui
    dialogs/mmwindow.cpp dialogs/mmwindow.h dialogs/mmwindow.ui
    dialogs/portwindow.h dialogs/portwindow.cpp dialogs/portwindow.ui
    dialogs/i8255window.h dialogs/i8255window.cpp dialogs/i8255window.ui
    dialogs/openconfigwindow.h dialogs/openconfigwindow.cpp dialogs/openconfigwindow.ui
    dialogs/exteditorwindow.h dialogs/exteditorwindow.cpp dialogs/exteditorwindow.ui
    dialogs/genericdbgwnd.h dialogs/genericdbgwnd.cpp
    dialogs/debugger/debugstyle.h dialogs/debugger/debugutil.h
    dialogs/debugger/celleditor.h dialogs/debugger/celleditor.cpp
    dialogs/debugger/disasmview.h dialogs/debugger/disasmview.cpp
    dialogs/debugger/registersview.h dialogs/debugger/registersview.cpp
    dialogs/debugger/memoryview.h dialogs/debugger/memoryview.cpp
    dialogs/debugger/sideviews.h dialogs/debugger/sideviews.cpp
    dialogs/debugger/debuggerwindow.h dialogs/debugger/debuggerwindow.cpp
    dialogs/debugger/memorywindow.h dialogs/debugger/memorywindow.cpp
    dialogs/smkwindow.h dialogs/smkwindow.cpp
    dialogs/azbkwindow.h dialogs/azbkwindow.cpp
    dialogs/bkscreenwindow.h dialogs/bkscreenwindow.cpp
    dialogs/taperecorder.h dialogs/taperecorder.cpp dialogs/taperecorder.ui
    dialogs/keyboardwindow.h dialogs/keyboardwindow.cpp
    dialogs/serialwindow.h dialogs/serialwindow.cpp

    renderers/renderer_sdl2.h
    renderers/renderer_qt.h
    ${OPENGL_FILES}

    libs/md4c/md4c.h libs/md4c/md4c.c libs/md4c/md4c-html.h libs/md4c/md4c-html.c libs/md4c/entity.h libs/md4c/entity.c

    tests/8080exe.asm tests/8080pre.asm
    tests/zexall.asm
    tests/i8253_test.asm
    tests/i8080.asm

    ${MCP_GUI_FILES}
)

set(PROJECT_SOURCES ${EMULATOR_SOURCES} ${GUI_SOURCES})

if(ENABLE_GUI)

# Adding Qt base translations

find_package(Qt${QT_VERSION_MAJOR} REQUIRED Core)
if(NOT ${Qt6Core_DIR} STREQUAL "")
    set(QT_TRANSLATIONS_DIR "${Qt6Core_DIR}/../../../translations")
else()
    set(QT_TRANSLATIONS_DIR "${Qt5Core_DIR}/../../../translations")
endif()

# An older Qt lacks some of them (Qt 5.6 has no qtbase_bg.qm): then the copy
# from a newer Qt kept in translations/qt is taken
set(QT_TRANSLATION_FILES "")
foreach(LANG ${SUPPORTED_LANGUAGES})
    set(QT_TRANSLATION_FILE "${QT_TRANSLATIONS_DIR}/qtbase_${LANG}.qm")
    set(QT_TRANSLATION_FALLBACK "${CMAKE_CURRENT_SOURCE_DIR}/translations/qt/qtbase_${LANG}.qm")
    if(EXISTS ${QT_TRANSLATION_FILE})
        list(APPEND QT_TRANSLATION_FILES ${QT_TRANSLATION_FILE})
    elseif(EXISTS ${QT_TRANSLATION_FALLBACK})
        list(APPEND QT_TRANSLATION_FILES ${QT_TRANSLATION_FALLBACK})
    else()
        message(WARNING "Qt translation (qtbase_${LANG}.qm) not found: ${QT_TRANSLATION_FILE}")
    endif()
endforeach()

if(QT_TRANSLATION_FILES STREQUAL "")
    message(FATAL_ERROR "No any Qt translations found.")
endif()

file(WRITE ${CMAKE_BINARY_DIR}/qt_base.qrc "<RCC>\n  <qresource prefix=\"/i18n\">\n")
foreach(FILE ${QT_TRANSLATION_FILES})
    get_filename_component(FILENAME ${FILE} NAME)
    file(APPEND ${CMAKE_BINARY_DIR}/qt_base.qrc "    <file alias=\"${FILENAME}\">${FILE}</file>\n")
endforeach()
file(APPEND ${CMAKE_BINARY_DIR}/qt_base.qrc "  </qresource>\n</RCC>\n")

set(RESOURCE_FILES
    resources.qrc
    ${CMAKE_BINARY_DIR}/qt_base.qrc
)

# Build project

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    QT6_ADD_RESOURCES(PROJECT_RESOURCES
        ${RESOURCE_FILES}
    )
    qt_add_executable(${PROJECT_NAME}
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
        ${PROJECT_RESOURCES}
    )

    # Creates the update_translations and release_translations targets. lupdate
    # is run over the sources of the target, so the build directories sitting
    # inside the source tree are not scanned.
    qt_add_translations(${PROJECT_NAME} TS_FILES
        ${TS_FILES}
    )

    if(UPDATE_TRANSLATIONS)
        add_dependencies(${PROJECT_NAME} update_translations)
    endif()
else()
    # For Qt5: making qms manually and putting them to a separate resource file
    find_program(LRELEASE_EXECUTABLE lrelease)

    set(QRC_FILE ${CMAKE_BINARY_DIR}/translations.qrc)
    file(WRITE ${QRC_FILE} "<RCC>\n    <qresource prefix=\"/i18n\">\n")

    foreach(_ts_file ${TS_FILES})
        get_filename_component(_qt_id ${_ts_file} NAME_WE)
        set(QM_FILE ${CMAKE_BINARY_DIR}/${_qt_id}.qm)
        # Made at configure time too: the resource rule lists the files of the
        # qrc then, and a missing one breaks it. The command below remakes it
        # whenever the .ts changes; without it a translation edited after the
        # configure never reached the build
        execute_process(COMMAND ${LRELEASE_EXECUTABLE} ${_ts_file} -qm  ${QM_FILE})
        add_custom_command(
            OUTPUT ${QM_FILE}
            COMMAND ${LRELEASE_EXECUTABLE} ${_ts_file} -qm ${QM_FILE}
            DEPENDS ${_ts_file}
            VERBATIM
        )
        file(APPEND ${QRC_FILE} "        <file alias=\"${_qt_id}\">${QM_FILE}</file>\n")
    endforeach()

    file(APPEND ${QRC_FILE} "    </qresource>\n</RCC>\n")

    if(UPDATE_TRANSLATIONS)
        find_program(LUPDATE_EXECUTABLE lupdate)
        if(LUPDATE_EXECUTABLE)
            # lupdate is given the project sources instead of the source tree:
            # scanning the tree would also walk the build directories that live
            # inside it and fill the .ts files with generated code. This is what
            # qt_add_translations does for Qt6.
            set(LUPDATE_SOURCES ${PROJECT_SOURCES})
            list(FILTER LUPDATE_SOURCES EXCLUDE REGEX [[\.(md|txt|qrc|png|ico|rc)$]])
            add_custom_target(update_translations
                COMMAND ${LUPDATE_EXECUTABLE} ${LUPDATE_SOURCES} -ts ${TS_FILES}
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                COMMENT "Updating translation files..."
            )
        endif()
    endif()

    qt5_add_resources(PROJECT_RESOURCES
        ${RESOURCE_FILES}
        ${QRC_FILE}
    )

    add_executable(${PROJECT_NAME}
        ${PROJECT_SOURCES}
        ${PROJECT_RESOURCES}
    )

    if(UPDATE_TRANSLATIONS AND TARGET update_translations)
        add_dependencies(${PROJECT_NAME} update_translations)
    endif()
endif()

target_include_directories(${PROJECT_NAME} PUBLIC
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_SOURCE_DIR}/libs/dsk_tools/include/
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    dsk_tools_core
)

# The flag is set on this target only: eCat3-headless is built from the same
# directory and must not see it. The release scripts look for HAVE_QT_SVG in
# build.ninja to decide whether the Svg library has to be shipped.
if(TARGET Qt${QT_VERSION_MAJOR}::Svg)
    target_link_libraries(${PROJECT_NAME} PRIVATE Qt${QT_VERSION_MAJOR}::Svg)
    target_compile_definitions(${PROJECT_NAME} PRIVATE HAVE_QT_SVG)
    message(STATUS "Qt Svg found: the on-screen keyboard is enabled")
else()
    message(STATUS "Qt Svg not found: the on-screen keyboard is disabled")
endif()

# SDL2 libraries (only when using SDL2 renderer or SDL2 audio)
if(RENDERER_SDL2 OR USE_SDL_AUDIO)
    target_include_directories(${PROJECT_NAME} BEFORE PRIVATE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(${PROJECT_NAME} PRIVATE ${SDL2_LIBRARIES})
endif()

# The render thread asks Windows for a 1 ms timer (timeBeginPeriod), whatever
# the audio back end is
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE winmm)
endif()

# miniaudio platform dependencies
if(NOT USE_SDL_AUDIO)
    if(WIN32)
        target_link_libraries(${PROJECT_NAME} PRIVATE winmm ole32)
    elseif(APPLE)
        find_library(COREAUDIO_FRAMEWORK CoreAudio)
        find_library(AUDIOUNIT_FRAMEWORK AudioUnit)
        find_library(COREFOUNDATION_FRAMEWORK CoreFoundation)
        target_link_libraries(${PROJECT_NAME} PRIVATE
            ${COREAUDIO_FRAMEWORK}
            ${AUDIOUNIT_FRAMEWORK}
            ${COREFOUNDATION_FRAMEWORK}
        )
    else()
        # Linux
        target_link_libraries(${PROJECT_NAME} PRIVATE pthread m dl)
    endif()
endif()

if(QT_VERSION_MAJOR EQUAL 6 AND RENDERER_OPENGL)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        Qt${QT_VERSION_MAJOR}::OpenGLWidgets
    )
endif()

# A static Qt links every plugin of the kit into the exe: ten image formats
# (webp, tiff, jpeg with libjpeg...) cost 1.4 MB. The program reads PNG, which
# QtGui decodes itself, and GIF (the tape recorder animation); the keyboard
# draws its SVG through QSvgRenderer, not through an icon engine. A shared
# build loads plugins at run time, and the call changes nothing there
if(QT_VERSION_MAJOR EQUAL 6 AND COMMAND qt_import_plugins)
    qt_import_plugins(${PROJECT_NAME}
        INCLUDE_BY_TYPE imageformats Qt::QGifPlugin
        EXCLUDE_BY_TYPE iconengines
    )
endif()

# Different platforms setup

if(APPLE)
    if(${QT_VERSION} VERSION_LESS 6.1.0)
      set(BUNDLE_ID_OPTION MACOSX_BUNDLE_GUI_IDENTIFIER com.example.${PROJECT_NAME})
    endif()

    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum macOS deployment version" FORCE)
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "Build universal binary for macOS" FORCE)
    set(ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/files/ecat.icns")
    set(PLIST_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/files/Info.plist")
    set_target_properties(${PROJECT_NAME} PROPERTIES
        ${BUNDLE_ID_OPTION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_ICON_FILE "ecat.icns"
        MACOSX_BUNDLE_INFO_PLIST "${PLIST_FILE}"
    )
  target_sources(${PROJECT_NAME} PRIVATE ${ICON_FILE})
  add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy "${ICON_FILE}" "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>/Contents/Resources/"
  )
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES
    WIN32_EXECUTABLE TRUE
)

endif() # ENABLE_GUI

include(GNUInstallDirs)

# Passing version to the application

set(CMAKE_CONFIGURE_FILE_CONTENT_NEWLINE_STYLE UNIX)
# Into the build directory, like the web build does: every build directory
# configured from one tree used to rewrite the same src/globals.h, so the last
# one configured decided the version and the options all of them compiled
configure_file (globals.h.in ${CMAKE_CURRENT_BINARY_DIR}/globals.h @ONLY NEWLINE_STYLE LF)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/globals.h)
    # Left by a configure of an older tree; found first, it would hide the
    # generated one
    file(REMOVE ${CMAKE_CURRENT_SOURCE_DIR}/globals.h)
endif()

if(ENABLE_GUI)
    install(TARGETS ${PROJECT_NAME}
        BUNDLE DESTINATION .
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    if(QT_VERSION_MAJOR EQUAL 6)
        qt_finalize_executable(${PROJECT_NAME})
    endif()
endif()

# Check the core in its own language mode even when a frontend needs C++17.
# The older MinGW kits only build the Qt 5 frontend.
if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$" AND NOT MSVC)
    set(core_cxx11_sources ${ECAT_CORE_SOURCES})
    list(FILTER core_cxx11_sources INCLUDE REGEX "/src/emulator/")
    add_library(check_core_cxx11 OBJECT EXCLUDE_FROM_ALL ${core_cxx11_sources})
    set_target_properties(check_core_cxx11 PROPERTIES
        CXX_STANDARD 11 CXX_EXTENSIONS OFF AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    target_compile_options(check_core_cxx11 PRIVATE -pedantic-errors)
    target_link_libraries(check_core_cxx11 PRIVATE dsk_tools_core)
    if(QT_VERSION_MAJOR EQUAL 5 AND NOT ENABLE_HEADLESS AND NOT ENABLE_SELFTEST)
        # thread_compat.h selects QThread on MinGW 4.9 or with FORCE_QT_THREADING.
        target_link_libraries(check_core_cxx11 PRIVATE Qt5::Core)
    else()
        target_compile_definitions(check_core_cxx11 PRIVATE FORCE_STD_THREADING)
    endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9")
        # These GCC versions diagnose the semicolon after the flag operators
        # in definitions.h. Keep project headers under -pedantic-errors.
        target_include_directories(check_core_cxx11 SYSTEM PRIVATE
            $<TARGET_PROPERTY:dsk_tools_core,INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
endif()

# The two console programs share the same Qt-free objects, including the
# in-memory renderer. Only the frontend needs the optional MCP server.
if(ENABLE_HEADLESS OR ENABLE_SELFTEST)
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTOUIC OFF)
    set(CMAKE_AUTORCC OFF)

    add_library(ecat_console_core OBJECT
        ${ECAT_CORE_SOURCES}
        headless/renderer_null.h headless/renderer_null.cpp
    )

    target_compile_features(ecat_console_core PUBLIC cxx_std_17)

    target_include_directories(ecat_console_core PUBLIC
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/libs/dsk_tools/include/
    )

    target_link_libraries(ecat_console_core PUBLIC dsk_tools_core)

    if(WIN32)
        target_link_libraries(ecat_console_core PUBLIC winmm)
    endif()

    # std::thread and std::mutex, never the Qt ones: there is no Qt here
    target_compile_definitions(ecat_console_core PUBLIC FORCE_STD_THREADING USE_MINI_INI)

    # The flags Qt puts on the windowed target for MSVC. Without -permissive-
    # the core does not compile (it spells && and || as "and" and "or"), and
    # without -utf-8 the Cyrillic string literals are read in the ANSI codepage
    if(MSVC)
        target_compile_options(ecat_console_core PUBLIC -Zc:__cplusplus -permissive- -utf-8)
    endif()

    if(USE_SDL_AUDIO)
        # Only the GUI entry point includes SDL.h and provides SDL_main.
        set(sdl_audio_libraries ${SDL2_LIBRARIES})
        list(REMOVE_ITEM sdl_audio_libraries SDL2::SDL2main SDL2main ${SDL2MAIN_LIBRARY})
        target_include_directories(ecat_console_core BEFORE PRIVATE ${SDL2_INCLUDE_DIRS})
        target_link_libraries(ecat_console_core PUBLIC ${sdl_audio_libraries})
    else()
        if(WIN32)
            target_link_libraries(ecat_console_core PUBLIC ole32)
        elseif(APPLE)
            find_library(COREAUDIO_FRAMEWORK CoreAudio)
            find_library(AUDIOUNIT_FRAMEWORK AudioUnit)
            find_library(COREFOUNDATION_FRAMEWORK CoreFoundation)
            target_link_libraries(ecat_console_core PUBLIC
                ${COREAUDIO_FRAMEWORK}
                ${AUDIOUNIT_FRAMEWORK}
                ${COREFOUNDATION_FRAMEWORK}
            )
        else()
            target_link_libraries(ecat_console_core PUBLIC pthread m dl)
        endif()
    endif()
endif()

if(ENABLE_HEADLESS)
    add_executable(${PROJECT_NAME}-headless headless/headless_main.cpp ${MCP_FILES})
    target_link_libraries(${PROJECT_NAME}-headless PRIVATE ecat_console_core)
    set_target_properties(${PROJECT_NAME}-headless PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
    install(TARGETS ${PROJECT_NAME}-headless RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(ENABLE_SELFTEST)
    enable_testing()
    add_executable(${PROJECT_NAME}-selftest ../tests/selftest/selftest_main.cpp)
    target_link_libraries(${PROJECT_NAME}-selftest PRIVATE ecat_console_core)
    set_target_properties(${PROJECT_NAME}-selftest PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
    add_test(NAME selftest COMMAND ${PROJECT_NAME}-selftest
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../deploy")
    set_tests_properties(selftest PROPERTIES TIMEOUT 180)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME check_deploy COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/check_deploy.py")
        add_test(NAME check_tables COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/../tests/check_tables.py")
        if(ENABLE_HEADLESS)
            add_test(NAME check_headless COMMAND "${Python3_EXECUTABLE}" -B
                     "${CMAKE_CURRENT_SOURCE_DIR}/../tests/check_headless.py"
                     --exe "$<TARGET_FILE:${PROJECT_NAME}-headless>")
            set_tests_properties(check_headless PROPERTIES TIMEOUT 180)
        endif()
    endif()
endif()

# The compiler's own warnings. Off by default: the tree has not been cleaned
# against them, and a release build is not the place to read a thousand lines.
# A pass with them on is the cheapest search there is for a class of bugs -
# operator precedence, uninitialised members, signed/unsigned comparisons
option(ENABLE_WARNINGS "Build with the compiler warnings on (-Wall -Wextra, /W4)" OFF)
if(ENABLE_WARNINGS)
    foreach(WARN_TARGET ${PROJECT_NAME} ecat_console_core ${PROJECT_NAME}-headless ${PROJECT_NAME}-selftest)
        if(TARGET ${WARN_TARGET})
            if(MSVC)
                target_compile_options(${WARN_TARGET} PRIVATE /W4)
            else()
                target_compile_options(${WARN_TARGET} PRIVATE -Wall -Wextra)
            endif()
        endif()
    endforeach()
endif()

# Physical keyboard regressions run all platform tables on any build host.
option(ENABLE_HOST_KEY_TESTS "Build physical host keyboard regression checks" OFF)
if(ENABLE_HOST_KEY_TESTS)
    enable_testing()
    add_executable(host-key-tests ../tests/host_key_tests.cpp)
    target_include_directories(host-key-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    set_target_properties(host-key-tests PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
    if(MSVC)
        target_compile_options(host-key-tests PRIVATE /utf-8 /permissive-)
    endif()
    add_test(NAME host-keys COMMAND host-key-tests)
endif()
