# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
option(HIVEDB_SIMD "Build supported BLAKE3 C intrinsic backends alongside the portable one" ON)

# Compile the actual source without executing target code. This also checks the
# intrinsic headers and the toolchain's selected ABI during cross compilation.
function(hivedb_blake3_backend backend)
    set(source "${HIVEDB_BLAKE3_INCLUDE_DIR}/blake3_${backend}.c")
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    try_compile(supported SOURCES "${source}" NO_CACHE
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
        COMPILE_DEFINITIONS ${ARGN})
    if(supported)
        target_sources(hivedb PRIVATE "${source}")
        # Never let these flags reach the dispatcher, the engine or consumers.
        set_property(SOURCE "${source}" APPEND PROPERTY COMPILE_OPTIONS ${ARGN})
        set(backends "${backends};${backend}" PARENT_SCOPE)
    endif()
endfunction()

function(hivedb_configure_blake3)
    set(backends portable)
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" arch)
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
        # A multi-architecture archive needs a backend valid for every slice.
        set(arch "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    if(HIVEDB_SIMD AND CMAKE_C_COMPILER_ID MATCHES "^(AppleClang|Clang|GNU)$")
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$" AND arch MATCHES "^(x86_64|amd64)$")
            hivedb_blake3_backend(sse2 -msse2)
            hivedb_blake3_backend(sse41 -msse4.1)
            hivedb_blake3_backend(avx2 -mavx2)
            hivedb_blake3_backend(avx512 -mavx512f -mavx512vl)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND arch MATCHES "^(aarch64|arm64)$"
                AND CMAKE_C_BYTE_ORDER STREQUAL "LITTLE_ENDIAN")
            hivedb_blake3_backend(neon)
        endif()
    endif()

    foreach(backend IN ITEMS sse2 sse41 avx2 avx512)
        if(NOT backend IN_LIST backends)
            string(TOUPPER "${backend}" upper)
            target_compile_definitions(hivedb PRIVATE BLAKE3_NO_${upper})
        endif()
    endforeach()
    if(neon IN_LIST backends)
        target_compile_definitions(hivedb PRIVATE BLAKE3_USE_NEON=1)
    else()
        target_compile_definitions(hivedb PRIVATE BLAKE3_USE_NEON=0)
    endif()
    message(STATUS "HiveDB BLAKE3 backends: ${backends}")
endfunction()

hivedb_configure_blake3()
