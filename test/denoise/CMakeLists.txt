# Standalone build of the denoise chain, for machines without Qt.
#
#   cmake -S . -B build -DWAMR_DIR=~/wasm-micro-runtime
#   cmake --build build -j
#   ./build/ft891-denisetest recording.wav denoised.wav
#
# It needs a C and a C++ compiler and wasm-micro-runtime; nothing else, no Qt
# and no PortAudio. run.sh does all of it on AlmaLinux.
cmake_minimum_required(VERSION 3.19)
project(ft891-denisetest LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(RR_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)

# ------------------------------------------------ wasm-micro-runtime
# Either a source tree (-DWAMR_DIR=...), built exactly as the server builds it,
# or an iwasm already installed on the system (AlmaLinux: EPEL carries
# wasm-micro-runtime-devel). The interpreter must have SIMD: the module's
# inner loops are compiled for simd128, and a runtime without it rejects it —
# which the test then says out loud rather than quietly passing audio through.
set(WAMR_DIR "" CACHE PATH "wasm-micro-runtime source tree")

if(WAMR_DIR)
    set(WAMR_BUILD_INTERP        1)
    set(WAMR_BUILD_FAST_INTERP   1)
    set(WAMR_BUILD_AOT           0)
    set(WAMR_BUILD_JIT           0)
    set(WAMR_BUILD_SIMD          1)
    set(WAMR_BUILD_REF_TYPES     1)
    set(WAMR_BUILD_MULTI_MODULE  0)
    set(WAMR_BUILD_LIBC_WASI     0)
    set(WAMR_BUILD_LIBC_BUILTIN  0)
    set(WAMR_BUILD_APP_FRAMEWORK 0)
    include(${WAMR_DIR}/build-scripts/runtime_lib.cmake)

    add_library(rr_wamr STATIC ${WAMR_RUNTIME_LIB_SOURCE})
    target_include_directories(rr_wamr PUBLIC ${WAMR_DIR}/core/iwasm/include)
    set_target_properties(rr_wamr PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
    set(RR_WAMR_LIBS rr_wamr)
    message(STATUS "wasm-micro-runtime: source tree ${WAMR_DIR}")
else()
    find_path(WAMR_INCLUDE_DIR wasm_export.h)
    find_library(WAMR_LIBRARY NAMES iwasm vmlib wasm-micro-runtime)
    if(NOT WAMR_INCLUDE_DIR OR NOT WAMR_LIBRARY)
        message(FATAL_ERROR
            "wasm-micro-runtime not found.\n"
            "  Either pass a checkout: cmake -S . -B build -DWAMR_DIR=/path/to/wasm-micro-runtime\n"
            "  or install the system one: dnf install wasm-micro-runtime-devel (EPEL)\n"
            "The runtime must be built with the fast interpreter and SIMD.")
    endif()
    set(RR_WAMR_LIBS ${WAMR_LIBRARY})
    message(STATUS "wasm-micro-runtime: system ${WAMR_LIBRARY}")
endif()

# ------------------------------------------------------------- the test
add_executable(ft891-denisetest
    denoisetest.cpp
    ${RR_ROOT}/common/denoise/hopresampler.cpp
    ${RR_ROOT}/common/denoise/denoiser.cpp
    ${RR_ROOT}/common/denoise/wasmcore.cpp
)
target_include_directories(ft891-denisetest PRIVATE
    ${RR_ROOT}/common/denoise
    ${WAMR_INCLUDE_DIR}
)
target_compile_definitions(ft891-denisetest PRIVATE
    DENOISE_WASM_PATH="${RR_ROOT}/common/denoise/wasm/denoise.wasm"
)
target_link_libraries(ft891-denisetest PRIVATE ${RR_WAMR_LIBS} m)
