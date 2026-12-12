# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.31)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_CURRENT_BINARY_DIR)
    message(FATAL_ERROR "Use an out-of-source build, for example cmake -S . -B build")
endif()
project(HiveDB VERSION 0.1.0 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(MSVC)
    # The supported Visual Studio toolchain does not advertise cxx_std_26.
    set(CMAKE_CXX_STANDARD 20)
else()
    set(CMAKE_CXX_STANDARD 26)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Windows defaults to personal capture inspection. The full storage build
# remains opt-in there for compatibility tests.
option(HIVEDB_READER_ONLY "Build only the capture reader and read-only CLI" "${WIN32}")

# Keep the externally sourced portable C backend inside the archive. No external digest library
# or accelerator runtime is required by an installed C++ consumer.
include(cmake/Blake3Source.cmake)
add_library(hivedb STATIC
    src/format/reader.cpp
    src/store/records.cpp
    src/fix.cpp
    src/replay.cpp
    "${HIVEDB_BLAKE3_INCLUDE_DIR}/blake3.c"
    "${HIVEDB_BLAKE3_INCLUDE_DIR}/blake3_dispatch.c"
    "${HIVEDB_BLAKE3_INCLUDE_DIR}/blake3_portable.c")
add_library(HiveDB::hivedb ALIAS hivedb)
if(HIVEDB_READER_ONLY)
    target_compile_definitions(hivedb PUBLIC HIVEDB_READER_ONLY=1)
else()
    target_sources(hivedb PRIVATE
        src/store/writer.cpp
        src/store/mirrored_writer.cpp
        src/store/checkpoint.cpp)
endif()
set_target_properties(hivedb PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)
target_compile_features(hivedb PUBLIC cxx_std_${CMAKE_CXX_STANDARD})
target_include_directories(hivedb
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
           "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE src "${HIVEDB_BLAKE3_INCLUDE_DIR}")
include(cmake/Blake3.cmake)

option(HIVEDB_FILE_CHECKPOINTS "Use disposable cross-open checkpoints where supported" ON)
set(HIVEDB_CHECKPOINT_BACKEND "")
if(HIVEDB_FILE_CHECKPOINTS AND NOT HIVEDB_READER_ONLY)
    if(APPLE)
        set(HIVEDB_CHECKPOINT_BACKEND HIVEDB_MACOS_CHECKPOINTS)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD" AND CMAKE_SYSTEM_VERSION VERSION_GREATER_EQUAL 15.1)
        set(HIVEDB_CHECKPOINT_BACKEND HIVEDB_UFS_CHECKPOINTS)
    endif()
endif()
if(HIVEDB_CHECKPOINT_BACKEND)
    target_compile_definitions(hivedb PRIVATE ${HIVEDB_CHECKPOINT_BACKEND})
endif()

add_executable(hive tools/hive.cpp tools/record_commands.cpp)
if(WIN32)
    target_sources(hivedb PRIVATE src/format/win32.cpp)
elseif(NOT HIVEDB_READER_ONLY)
    target_sources(hive PRIVATE tools/local_writer.cpp)
endif()
target_include_directories(hive PRIVATE src "${HIVEDB_BLAKE3_INCLUDE_DIR}")
target_link_libraries(hive PRIVATE HiveDB::hivedb)
if(NOT HIVEDB_READER_ONLY)
    add_executable(trading_session examples/trading_session.cpp)
    target_link_libraries(trading_session PRIVATE HiveDB::hivedb)
endif()
foreach(target IN ITEMS hivedb hive)
    target_compile_options(${target} PRIVATE
        "$<$<COMPILE_LANG_AND_ID:CXX,AppleClang,Clang,GNU>:-fno-fast-math>"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/fp:strict>")
endforeach()

install(TARGETS hivedb EXPORT HiveDBTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(TARGETS hive RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(HIVEDB_READER_ONLY)
    # Direct consumers get the same read-only surface as the exported target,
    # even without CMake compile definitions.
    install(FILES include/hivedb/reader.hpp include/hivedb/fix.hpp
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/hivedb")
    install(FILES include/hivedb/record_reader.hpp
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/hivedb" RENAME records.hpp)
else()
    install(FILES
        include/hivedb/adaptive_batch.hpp
        include/hivedb/buffered_writer.hpp
        include/hivedb/commit_group.hpp
        include/hivedb/fix.hpp
        include/hivedb/mirror_recovery.hpp
        include/hivedb/mirrored_writer.hpp
        include/hivedb/reader.hpp
        include/hivedb/record_reader.hpp
        include/hivedb/records.hpp
        include/hivedb/spike_latch.hpp
        include/hivedb/writer.hpp
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/hivedb")
endif()
install(FILES LICENSE NOTICE DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/HiveDB")
install(FILES
    "${blake3_root}/LICENSE_A2"
    "${blake3_root}/LICENSE_A2LLVM"
    "${blake3_root}/LICENSE_CC0"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/HiveDB/blake3")

set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/HiveDB")
configure_package_config_file(cmake/HiveDBConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/HiveDBConfig.cmake" INSTALL_DESTINATION "${package_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/HiveDBConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY ExactVersion)
install(EXPORT HiveDBTargets NAMESPACE HiveDB:: DESTINATION "${package_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/HiveDBConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/HiveDBConfigVersion.cmake"
        DESTINATION "${package_dir}")

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
