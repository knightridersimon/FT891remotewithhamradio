cmake_minimum_required(VERSION 3.19)
project(FT891Remote VERSION 0.1.30 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# rcc compresses with zstd by default and then guards on
# qResourceFeatureZstd, which QtCore only exports when it was built with zstd.
# A binary linked against a Qt that has it refuses to start on one that has
# not. zlib is in every Qt build: the guard disappears.
set(CMAKE_AUTORCC_OPTIONS "--compress-algo;zlib")
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(FT891_BUILD_SERVER "Build the station server" ON)
option(FT891_BUILD_CLIENT "Build the QML client (desktop and Android)" ON)
option(FT891_BUILD_TESTS  "Build the CAT engine test harness" OFF)

if(ANDROID)
    # No serial port on the phone: the client only.
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Quick QuickControls2)
    set(FT891_BUILD_SERVER OFF)
    set(FT891_BUILD_TESTS OFF)
    set(FT891_BUILD_CLIENT ON)
else()
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Network)
    # The serial port only matters next to the radio: a client-only build
    # does not need the module installed.
    if(FT891_BUILD_SERVER OR FT891_BUILD_TESTS)
        find_package(Qt6 REQUIRED COMPONENTS SerialPort)
    endif()
    if(FT891_BUILD_SERVER)
        find_package(Qt6 REQUIRED COMPONENTS Widgets)
    endif()
    if(FT891_BUILD_CLIENT)
        find_package(Qt6 REQUIRED COMPONENTS Quick QuickControls2)
    endif()
endif()

# ------------------------------------------------------------- resources
# Attached to each executable rather than to the static library: a resource
# buried in an archive is dropped by the linker when nothing references it,
# and the program would start without its CAT description.
set(RR_CAT_QRC   ${CMAKE_CURRENT_SOURCE_DIR}/data/cat/cat.qrc)
set(RR_ICONS_QRC ${CMAKE_CURRENT_SOURCE_DIR}/icons/icons.qrc)

# Translations: none yet. When i18n/ft891remote_fr.ts exists, it is compiled
# and embedded; the code already looks for :/i18n/ft891remote_<lang>.qm.
set(RR_I18N_QRC "")
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/i18n/translations.qrc)
    set(RR_I18N_QRC ${CMAKE_CURRENT_SOURCE_DIR}/i18n/translations.qrc)
endif()

# Executable icon and version metadata, Windows only.
set(RR_SERVER_RC "")
set(RR_CLIENT_RC "")
if(WIN32)
    set(RR_ICON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/icons)
    configure_file(server/appicon.rc.in ${CMAKE_CURRENT_BINARY_DIR}/server_appicon.rc @ONLY)
    configure_file(client/appicon.rc.in ${CMAKE_CURRENT_BINARY_DIR}/client_appicon.rc @ONLY)
    set(RR_SERVER_RC ${CMAKE_CURRENT_BINARY_DIR}/server_appicon.rc)
    set(RR_CLIENT_RC ${CMAKE_CURRENT_BINARY_DIR}/client_appicon.rc)
endif()

# ---------------------------------------------------------- audio backend
# PortAudio has no Android host API upstream, so Android uses Oboe. Both sit
# behind the same AudioEngine interface.
if(ANDROID)
    include(FetchContent)
    # Oboe tags its releases without a prefix: 1.10.0, not v1.10.0.
    FetchContent_Declare(oboe
        GIT_REPOSITORY https://github.com/google/oboe.git
        GIT_TAG        1.10.0
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(oboe)
    set(RR_AUDIO_SOURCES common/audioengine_oboe.cpp)
    message(STATUS "Audio backend: Oboe")
else()
    find_path(PORTAUDIO_INCLUDE_DIR portaudio.h)
    find_library(PORTAUDIO_LIBRARY NAMES portaudio portaudio_x64 portaudio_static)
    if(NOT PORTAUDIO_INCLUDE_DIR OR NOT PORTAUDIO_LIBRARY)
        message(FATAL_ERROR "PortAudio not found. Debian: apt install portaudio19-dev. "
                            "Windows: vcpkg install portaudio:x64-windows")
    endif()
    set(RR_AUDIO_SOURCES common/audioengine.cpp)
    message(STATUS "Audio backend: PortAudio")
endif()

# ------------------------------------------------------------------- Opus
option(WITH_OPUS "Compress audio with Opus" ON)
set(OPUS_FROM_SOURCE FALSE)
if(WITH_OPUS AND ANDROID)
    # No system Opus on Android: built from source, like Oboe. Without it the
    # APK would fall back to raw PCM, 768 kbit/s over mobile data.
    include(FetchContent)
    FetchContent_Declare(opus
        GIT_REPOSITORY https://github.com/xiph/opus.git
        GIT_TAG        v1.5.2
        GIT_SHALLOW    TRUE)
    set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(opus)
    set(HAVE_OPUS TRUE)
    set(OPUS_FROM_SOURCE TRUE)
    message(STATUS "Opus: built from source (v1.5.2)")
else()
    find_path(OPUS_INCLUDE_DIR opus/opus.h)
    find_library(OPUS_LIBRARY NAMES opus)
    if(WITH_OPUS AND OPUS_INCLUDE_DIR AND OPUS_LIBRARY)
        set(HAVE_OPUS TRUE)
        message(STATUS "Opus: system library")
    else()
        set(HAVE_OPUS FALSE)
        message(WARNING "Opus not found: only 16-bit PCM will be available")
    endif()
endif()

# ---------------------------------------------------------------- denoise
# HamNoise's denoise core is denoise.wasm: two INT8 networks with their weights
# (4.5 MB of the 4.8), the vectorised kernel, and their own 21 MB memory. It
# imports nothing at all, which is what makes it portable: it is embedded in
# the server (common/denoise/denoise.qrc) and run by wasm-micro-runtime, linked
# statically — no JIT, no WebView, nothing to install beside the program.
#
# The runtime is fetched at configure time, as Oboe and Opus are for Android;
# pass FT891_WAMR_DIR to use a checkout already on the machine instead. With
# FT891_DENOISE=OFF a stub is built: the receive audio is sent untouched and
# the client's DNR page shows the core as missing.
option(FT891_DENOISE "Run HamNoise's denoise core (denoise.wasm) in the server" ON)
option(FT891_WAMR_DIR "wasm-micro-runtime checkout to use instead of fetching it" "")
set(RR_DENOISE_CORE_SRC common/denoise/core_stub.cpp)
set(RR_DENOISE_QRC "")
# The resource the server opens. The module itself everywhere but Windows,
# where it is the AOT file compiled from it (see further down).
set(RR_DENOISE_MODULE ":/denoise/wasm/denoise.wasm")
set(RR_DENOISE_MODULE_FILE "")
if(FT891_DENOISE AND NOT ANDROID)
    # One version for both halves: the runtime is built from this tag, and
    # wamrc must come from the same release or the AOT file it writes may be
    # refused by the runtime that reads it.
    set(RR_WAMR_TAG "WAMR-2.4.6")
    if(FT891_WAMR_DIR)
        set(RR_WAMR_ROOT ${FT891_WAMR_DIR})
    else()
        include(FetchContent)
        FetchContent_Declare(wamr
            GIT_REPOSITORY https://github.com/bytecodealliance/wasm-micro-runtime.git
            GIT_TAG        ${RR_WAMR_TAG}
            GIT_SHALLOW    TRUE)
        # Populated rather than made available: only the runtime library is
        # wanted here, not the iwasm program built next to it.
        FetchContent_Populate(wamr)
        set(RR_WAMR_ROOT ${wamr_SOURCE_DIR})
    endif()

    # Fast interpreter: the kernel of the module is compiled for simd128, and
    # the module carries bulk memory, reference types and multi-value as well.
    # It imports nothing, so no libc and no WASI.
    set(WAMR_BUILD_INTERP        1)
    set(WAMR_BUILD_FAST_INTERP   1)
    # Windows cannot run the module through the interpreter. The SIMD proposal
    # is implemented with SIMDe there, and runtime_lib.cmake switches SIMDe off
    # on Windows — its C leans on GCC statement expressions, which MSVC does
    # not accept — so the loader rejects the module with "v128 value type
    # requires simd feature" and the receive audio comes out untouched. AOT is
    # the way round it: wamrc compiles the module to machine code once, in this
    # build, and the runtime only has to execute it.
    if(WIN32)
        set(WAMR_BUILD_AOT 1)
    else()
        set(WAMR_BUILD_AOT 0)
    endif()
    set(WAMR_BUILD_JIT           0)
    set(WAMR_BUILD_FAST_JIT      0)
    set(WAMR_BUILD_SIMD          1)
    set(WAMR_BUILD_REF_TYPES     1)
    set(WAMR_BUILD_MULTI_MODULE  0)
    set(WAMR_BUILD_LIBC_WASI     0)
    set(WAMR_BUILD_LIBC_BUILTIN  0)
    set(WAMR_BUILD_APP_FRAMEWORK 0)
    set(WAMR_BUILD_SPEC_TEST     0)
    set(WAMR_BUILD_DEBUG         0)
    # runtime_lib.cmake takes the sources of the platform layer from this name
    # and has no default: left unset, it tries to include
    # core/shared/platform//shared_platform.cmake and configure stops there.
    if(APPLE)
        set(WAMR_BUILD_PLATFORM "darwin")
    elseif(WIN32)
        set(WAMR_BUILD_PLATFORM "windows")
    elseif(UNIX)
        set(WAMR_BUILD_PLATFORM "linux")
    else()
        message(FATAL_ERROR "No wasm-micro-runtime platform for this system")
    endif()
    # The runtime is C, and this project only asked for C++ until now.
    enable_language(C)
    include(${RR_WAMR_ROOT}/build-scripts/runtime_lib.cmake)

    add_library(rr_wamr STATIC ${WAMR_RUNTIME_LIB_SOURCE})
    target_include_directories(rr_wamr PUBLIC ${RR_WAMR_ROOT}/core/iwasm/include)
    set_target_properties(rr_wamr PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

    set(RR_DENOISE_CORE_SRC common/denoise/wasmcore.cpp)
    if(WIN32)
        # wamrc is the AOT compiler, from the release the runtime was taken
        # from. Kept in the build tree: once per build, and nothing to install.
        set(RR_WAMRC ${CMAKE_CURRENT_BINARY_DIR}/wamrc/wamrc.exe)
        if(NOT EXISTS ${RR_WAMRC})
            set(RR_WAMRC_ZIP ${CMAKE_CURRENT_BINARY_DIR}/wamrc.zip)
            message(STATUS "Downloading wamrc, the AOT compiler of ${RR_WAMR_TAG}")
            file(DOWNLOAD
                "https://github.com/bytecodealliance/wasm-micro-runtime/releases/download/${RR_WAMR_TAG}/wamrc-2.4.6-x86_64-windows-2022.zip"
                ${RR_WAMRC_ZIP}
                STATUS rr_download)
            list(GET rr_download 0 rr_download_code)
            if(NOT rr_download_code EQUAL 0)
                list(GET rr_download 1 rr_download_why)
                message(FATAL_ERROR "Could not download wamrc: ${rr_download_why}")
            endif()
            file(ARCHIVE_EXTRACT INPUT ${RR_WAMRC_ZIP}
                 DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/wamrc)
        endif()

        set(RR_DENOISE_MODULE_FILE ${CMAKE_CURRENT_BINARY_DIR}/denoise.aot)
        # The symbol table of the AOT loader is a static array of function
        # addresses. Visual Studio 18 folds fmin, fmax, trunc and rint into
        # intrinsics, and an intrinsic has no address to put in that array:
        # the build stops at aot_reloc_x86_64.c with "C2099: initializer is
        # not a constant". WAMR already forces floor and ceil out of intrinsic
        # form for the same reason, so the same pragma is added for the rest
        # of the libm names its table registers. /Oi- on that one file keeps
        # the compiler from inlining any of them.
        set(RR_AOT_RELOC ${RR_WAMR_ROOT}/core/iwasm/aot/arch/aot_reloc_x86_64.c)
        file(READ ${RR_AOT_RELOC} rr_reloc_src)
        string(FIND "${rr_reloc_src}" "#pragma function(fmin)" rr_reloc_patched)
        if(rr_reloc_patched EQUAL -1)
            string(REPLACE "#pragma function(ceilf)"
"#pragma function(ceilf)
#pragma function(fmin)
#pragma function(fminf)
#pragma function(fmax)
#pragma function(fmaxf)
#pragma function(trunc)
#pragma function(truncf)
#pragma function(rint)
#pragma function(rintf)"
                   rr_reloc_fixed "${rr_reloc_src}")
            file(WRITE ${RR_AOT_RELOC} "${rr_reloc_fixed}")
        endif()
        set_source_files_properties(${RR_AOT_RELOC} PROPERTIES COMPILE_OPTIONS "/Oi-")
        # --size-level=0 is the large code model: 64-bit relocations. The small
        # and medium models assume the code and its data land within 2 GB, and
        # with 4.5 MB of weights beside a 21 MB memory they do not: the loader
        # then dies on "relocation truncated to fit IMAGE_REL_AMD64_ADDR32".
        # --cpu is named rather than left to wamrc, which takes it from the
        # machine it runs on: on a build host whose CPU reports no AVX it picks
        # "generic", and then refuses this module — "SIMD compatibility check
        # failed" — because the kernel is compiled for the SIMD proposal. The
        # baseline asked for here is x86-64-v2, which is what the module's
        # 128-bit vectors need and what every x86-64 CPU since 2009 provides.
        execute_process(
            COMMAND ${RR_WAMRC} --target=x86_64 --cpu=x86-64-v2 --size-level=0
                    -o ${RR_DENOISE_MODULE_FILE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/common/denoise/wasm/denoise.wasm
            RESULT_VARIABLE rr_wamrc_result
            COMMAND_ERROR_IS_FATAL ANY)
        # 4.8 MB of module through a plain .qrc is a 30 MB C array for the
        # compiler to chew on, which MSVC takes badly. Big resources put the
        # bytes into an object file instead, and the resource is registered
        # just the same. The .qrc itself is written into the build tree,
        # because that is where the AOT file sits.
        file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/denoise_aot.qrc
"<RCC>
    <qresource prefix=\"/denoise\">
        <file alias=\"wasm/denoise.aot\">denoise.aot</file>
    </qresource>
</RCC>
")
        qt_add_big_resources(RR_DENOISE_QRC ${CMAKE_CURRENT_BINARY_DIR}/denoise_aot.qrc)
        set(RR_DENOISE_MODULE ":/denoise/wasm/denoise.aot")
        message(STATUS "Denoise core: denoise.aot (compiled ahead of time), "
                       "wasm-micro-runtime at ${RR_WAMR_ROOT}")
    else()
        # 4.8 MB of module through a plain .qrc is a 30 MB C array for the
        # compiler to chew on, which MSVC takes badly. Big resources put the
        # bytes into an object file instead, and the resource is registered
        # just the same.
        qt_add_big_resources(RR_DENOISE_QRC ${CMAKE_CURRENT_SOURCE_DIR}/common/denoise/denoise.qrc)
        message(STATUS "Denoise core: denoise.wasm, wasm-micro-runtime at ${RR_WAMR_ROOT}")
    endif()
else()
    message(STATUS "Denoise core: off, the receive audio is passed through")
endif()

# ---------------------------------------------------------------- denoise lib
# Kept apart from rr_common so that the client — desktop and Android alike —
# carries neither the runtime nor the 4.8 MB module: only the server denoises.
if(NOT ANDROID)
    add_library(rr_denoise STATIC
        common/denoise/hopresampler.cpp
        common/denoise/denoiser.cpp
        ${RR_DENOISE_CORE_SRC}
    )
    target_link_libraries(rr_denoise PUBLIC Qt6::Core)
    if(TARGET rr_wamr)
        target_link_libraries(rr_denoise PUBLIC rr_wamr)
    endif()
endif()

# ----------------------------------------------------------------- common
add_library(rr_common STATIC
    common/protocol.cpp
    common/chacha20.cpp
    common/crypto.cpp
    common/audiocodec.cpp
    common/resampler.cpp
    common/catcommands.cpp
    common/ft891.cpp
    common/speechproc.cpp
    common/audioengine_shared.cpp
    ${RR_AUDIO_SOURCES}
)
target_include_directories(rr_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(rr_common PUBLIC RR_VERSION="${PROJECT_VERSION}")
target_link_libraries(rr_common PUBLIC Qt6::Core Qt6::Network)
if(ANDROID)
    if(TARGET oboe::oboe)
        target_link_libraries(rr_common PUBLIC oboe::oboe)
    else()
        target_link_libraries(rr_common PUBLIC oboe)
    endif()
    target_include_directories(rr_common PUBLIC ${oboe_SOURCE_DIR}/include)
else()
    target_include_directories(rr_common PUBLIC ${PORTAUDIO_INCLUDE_DIR})
    target_link_libraries(rr_common PUBLIC ${PORTAUDIO_LIBRARY})
endif()
if(HAVE_OPUS)
    if(OPUS_FROM_SOURCE)
        target_link_libraries(rr_common PUBLIC Opus::opus)
        # The source tree lays the headers out flat, unlike a distribution
        # package, so audiocodec.cpp includes <opus.h> instead.
        target_compile_definitions(rr_common PUBLIC RR_OPUS_FLAT_HEADERS)
    else()
        target_include_directories(rr_common PUBLIC ${OPUS_INCLUDE_DIR})
        target_link_libraries(rr_common PUBLIC ${OPUS_LIBRARY})
    endif()
    target_compile_definitions(rr_common PUBLIC RR_HAVE_OPUS)
endif()

# The CAT engine: serial link and controller. Shared by the server and the
# test harness.
if(NOT ANDROID AND (FT891_BUILD_SERVER OR FT891_BUILD_TESTS))
    add_library(rr_cat STATIC
        server/ft891link.cpp
        server/ft891controller.cpp
        server/serialports.cpp
    )
    target_link_libraries(rr_cat PUBLIC rr_common Qt6::SerialPort)
    if(TARGET rr_denoise)
        target_link_libraries(rr_cat PUBLIC rr_denoise)
    endif()
endif()

# ----------------------------------------------------------------- server
if(FT891_BUILD_SERVER AND NOT ANDROID)
    add_executable(ft891remote-server WIN32
        server/main.cpp
        server/serverwindow.cpp
        server/servercore.cpp
        server/serverdaemon.cpp
        server/station.cpp
        server/cwkeyer.cpp
        common/i18n.cpp
        ${RR_CAT_QRC}
        ${RR_ICONS_QRC}
        ${RR_I18N_QRC}
        ${RR_DENOISE_QRC}
        ${RR_SERVER_RC}
    )
    target_link_libraries(ft891remote-server PRIVATE rr_cat Qt6::Widgets)
    # Which resource carries the core: the module itself, or the AOT file
    # compiled from it on Windows. servercore.cpp opens this path.
    target_compile_definitions(ft891remote-server PRIVATE
        RR_DENOISE_MODULE="${RR_DENOISE_MODULE}")
endif()

# ----------------------------------------------------------------- client
# One Qt Quick client for the desktop and for Android.
if(FT891_BUILD_CLIENT)
    set(RR_CLIENT_SOURCES
        client/qml/main.cpp
        client/qml/ft891bridge.cpp
        client/qml/androidservice.cpp
        client/clientcore.cpp
        client/rigctldserver.cpp
        common/i18n.cpp
        ${RR_CAT_QRC}
        ${RR_ICONS_QRC}
        ${RR_I18N_QRC}
        ${CMAKE_CURRENT_SOURCE_DIR}/client/qml/qml.qrc)

    if(ANDROID)
        qt_add_executable(ft891remote ${RR_CLIENT_SOURCES})
        # The manifest is generated from a template in a copy of the Android
        # folder under the build directory: nothing is written into the
        # sources, and the version follows project().
        math(EXPR RR_ANDROID_VERSION_CODE
             "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")
        set(RR_ANDROID_PACKAGE_DIR ${CMAKE_BINARY_DIR}/android-package)
        file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/android/
             DESTINATION ${RR_ANDROID_PACKAGE_DIR}
             PATTERN "AndroidManifest.xml.in" EXCLUDE)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/android/AndroidManifest.xml.in
                       ${RR_ANDROID_PACKAGE_DIR}/AndroidManifest.xml @ONLY)
        set_property(TARGET ft891remote PROPERTY
            QT_ANDROID_PACKAGE_SOURCE_DIR ${RR_ANDROID_PACKAGE_DIR})
        set(RR_ANDROID_MIN_SDK 26 CACHE STRING "Oldest Android release supported")
        set(RR_ANDROID_TARGET_SDK 36 CACHE STRING "Android API the app is compiled against")
        set_property(TARGET ft891remote PROPERTY QT_ANDROID_MIN_SDK_VERSION ${RR_ANDROID_MIN_SDK})
        set_property(TARGET ft891remote PROPERTY QT_ANDROID_TARGET_SDK_VERSION ${RR_ANDROID_TARGET_SDK})
        # AGP 9 ignores the package attribute of the manifest.
        set_property(TARGET ft891remote PROPERTY QT_ANDROID_PACKAGE_NAME "org.ft891remote.client")
        set_property(TARGET ft891remote PROPERTY QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}")
        set_property(TARGET ft891remote PROPERTY QT_ANDROID_VERSION_CODE ${RR_ANDROID_VERSION_CODE})
        message(STATUS "Android version ${PROJECT_VERSION} (code ${RR_ANDROID_VERSION_CODE})")
        # androiddeployqt scans the QML imports to decide which plugins to
        # ship. Without this path it may find none, and the app starts on
        # "module QtQuick.Controls plugin not found".
        set_property(TARGET ft891remote PROPERTY
            QT_QML_ROOT_PATH ${CMAKE_CURRENT_SOURCE_DIR}/client/qml)
    else()
        add_executable(ft891remote WIN32 ${RR_CLIENT_SOURCES} ${RR_CLIENT_RC})
    endif()
    target_include_directories(ft891remote PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client)
    target_link_libraries(ft891remote PRIVATE rr_common Qt6::Quick Qt6::QuickControls2)
endif()

# ------------------------------------------------------------------ tests
# A command-line harness that drives the CAT engine against a serial port —
# a real FT-891, or the simulator in test/ft891_sim.py on a pseudo-terminal.
if(FT891_BUILD_TESTS AND NOT ANDROID)
    add_executable(ft891-cattest test/cattest.cpp ${RR_CAT_QRC})
    target_link_libraries(ft891-cattest PRIVATE rr_cat)
    # Recognition of the FT-891's serial ports, without the hardware.
    add_executable(ft891-portstest test/serialports_test.cpp)
    target_link_libraries(ft891-portstest PRIVATE rr_cat)
    # The client's rigctld port, as fldigi and WSJT-X speak to it.
    add_executable(ft891-rigctldtest test/rigctld_test.cpp client/rigctldserver.cpp)
    target_link_libraries(ft891-rigctldtest PRIVATE rr_common)

    # The frequency parser, forms typed and forms shown.
    add_executable(ft891-freqtest test/frequency_test.cpp)
    target_link_libraries(ft891-freqtest PRIVATE rr_common)
    # The guided test on a real radio, with snapshot and restore.
    add_executable(ft891-fieldtest test/fieldtest.cpp ${RR_CAT_QRC})
    target_link_libraries(ft891-fieldtest PRIVATE rr_cat)

    # The denoise chain on a WAV, without Qt: the same sources the server
    # links, so a run here also says whether the core comes up in this build.
    # test/denoise/CMakeLists.txt builds it on its own, without Qt at all.
    if(TARGET rr_wamr)
        add_executable(ft891-denisetest
            test/denoise/denoisetest.cpp
            common/denoise/hopresampler.cpp
            common/denoise/denoiser.cpp
            common/denoise/wasmcore.cpp)
        target_include_directories(ft891-denisetest PRIVATE common/denoise)
        # The same bytes the server carries: the module, or on Windows the AOT
        # file compiled from it, so that a run here is a run of the server.
        if(RR_DENOISE_MODULE_FILE)
            set(RR_DENOISE_TEST_MODULE ${RR_DENOISE_MODULE_FILE})
        else()
            set(RR_DENOISE_TEST_MODULE ${CMAKE_CURRENT_SOURCE_DIR}/common/denoise/wasm/denoise.wasm)
        endif()
        target_compile_definitions(ft891-denisetest PRIVATE
            DENOISE_WASM_PATH="${RR_DENOISE_TEST_MODULE}")
        target_link_libraries(ft891-denisetest PRIVATE rr_wamr)
    endif()
endif()

# ----------------------------------------------------------- installation
include(GNUInstallDirs)

if(FT891_BUILD_SERVER AND NOT ANDROID)
    install(TARGETS ft891remote-server RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(FT891_BUILD_CLIENT AND NOT ANDROID)
    install(TARGETS ft891remote RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(NOT ANDROID)
    # The shortcuts carry @BINDIR@: the real install path goes in.
    set(BINDIR ${CMAKE_INSTALL_FULL_BINDIR})
    set(RR_DESKTOP_FILES "")
    if(FT891_BUILD_SERVER)
        list(APPEND RR_DESKTOP_FILES ft891remote-server)
    endif()
    if(FT891_BUILD_CLIENT)
        list(APPEND RR_DESKTOP_FILES ft891remote)
    endif()
    foreach(app IN LISTS RR_DESKTOP_FILES)
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/desktop/${app}.desktop
                       ${CMAKE_CURRENT_BINARY_DIR}/${app}.desktop @ONLY)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${app}.desktop
                DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
    endforeach()

    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/icons/hicolor
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons)

    if(UNIX AND NOT APPLE AND FT891_BUILD_SERVER)
        # A literal path, not CMAKE_INSTALL_LIBDIR: Debian qualifies that one
        # with the architecture, and systemd only looks in lib/systemd/user.
        install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/systemd/ft891remote-server.service
                DESTINATION lib/systemd/user)
    endif()
    if(UNIX AND NOT APPLE)
        # AppStream metadata: the launcher and the programs are those this
        # build installs.
        set(RR_METAINFO_BINARIES "")
        if(FT891_BUILD_CLIENT)
            set(RR_METAINFO_LAUNCHABLE ft891remote.desktop)
            string(APPEND RR_METAINFO_BINARIES "    <binary>ft891remote</binary>\n")
        else()
            set(RR_METAINFO_LAUNCHABLE ft891remote-server.desktop)
        endif()
        if(FT891_BUILD_SERVER)
            string(APPEND RR_METAINFO_BINARIES "    <binary>ft891remote-server</binary>\n")
        endif()
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/appstream/org.ft891remote.FT891Remote.metainfo.xml.in
                       ${CMAKE_CURRENT_BINARY_DIR}/org.ft891remote.FT891Remote.metainfo.xml @ONLY)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.ft891remote.FT891Remote.metainfo.xml
                DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo)
    endif()

    # Debian wants the package name, lower case, not the project's.
    install(FILES README.md LICENSE.txt CHANGELOG.md data/cat/ft891.json
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/ft891remote)

    if(UNIX AND NOT APPLE)
        # Debian requires a copyright file and a compressed changelog. A
        # native package's changelog is changelog.gz, without ".Debian". The
        # changelog is compressed at configure time; bump_version.sh edits
        # CMakeLists.txt, which triggers a new configure.
        set(RR_CHANGELOG_GZ ${CMAKE_CURRENT_BINARY_DIR}/changelog.gz)
        execute_process(
            COMMAND gzip -9 -n -c ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/changelog
            OUTPUT_FILE ${RR_CHANGELOG_GZ})
        install(FILES ${RR_CHANGELOG_GZ} ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/copyright
                DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/ft891remote)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/changelog)

        # Manual pages, compressed as Debian expects them.
        set(RR_MAN_PAGES "")
        if(FT891_BUILD_SERVER)
            list(APPEND RR_MAN_PAGES ft891remote-server)
        endif()
        if(FT891_BUILD_CLIENT)
            list(APPEND RR_MAN_PAGES ft891remote)
        endif()
        foreach(page IN LISTS RR_MAN_PAGES)
            execute_process(
                COMMAND gzip -9 -n -c ${CMAKE_CURRENT_SOURCE_DIR}/packaging/man/${page}.1
                OUTPUT_FILE ${CMAKE_CURRENT_BINARY_DIR}/${page}.1.gz)
            install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${page}.1.gz
                    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                         ${CMAKE_CURRENT_SOURCE_DIR}/packaging/man/${page}.1)
        endforeach()
    endif()
endif()

# ---------------------------------------------------------- Debian package
# Dependencies are not written by hand: dpkg-shlibdeps derives them from the
# libraries actually linked, which gives the right list on Ubuntu as on
# Raspberry Pi OS.
if(NOT ANDROID)
    set(CPACK_PACKAGE_NAME "ft891remote")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_CONTACT "FT891Remote Community <noreply@ft891remote.invalid>")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Remote operation of a Yaesu FT-891: audio, PTT and full CAT control")
    set(CPACK_PACKAGE_DESCRIPTION
"Operate a Yaesu FT-891 over the network, without Hamlib. A server runs next\\n\\
 to the radio and shares its audio, PTT and every setting reachable over CAT;\\n\\
 a Qt Quick client runs on the desktop or on Android.")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/")
    # Unstripped binaries are three times their useful size.
    set(CPACK_STRIP_FILES ON)
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_GENERATOR "DEB")
    set(CPACK_DEBIAN_PACKAGE_SECTION "hamradio")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "pipewire | pulseaudio")
    # QML modules are loaded at run time, never linked: dpkg-shlibdeps cannot
    # see them. Without them the client opens an empty window.
    if(FT891_BUILD_CLIENT)
        set(CPACK_DEBIAN_PACKAGE_DEPENDS
            "qml6-module-qtquick, qml6-module-qtquick-controls, qml6-module-qtquick-layouts, qml6-module-qtquick-templates, qml6-module-qtquick-window, qml6-module-qtqml-workerscript")
    endif()
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postinst)
        set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postinst;${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postrm")
    endif()
    include(CPack)
endif()
