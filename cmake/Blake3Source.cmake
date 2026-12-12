# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
# BLAKE3 1.8.2. Only selected sources, headers and license texts enter the
# build tree. No upstream build scripts run, even when using a local archive.
set(blake3_revision df610ddc3b93841ffc59a87e3da659a15910eb46)
set(blake3_sha256 3b5aab142e171a166eb530876d37eb70c4112ee3a0c9e18562f9c7401048dc2b)
set(blake3_dir "${CMAKE_CURRENT_BINARY_DIR}/_deps")
set(blake3_root "${blake3_dir}/BLAKE3-${blake3_revision}")
set(HIVEDB_BLAKE3_ARCHIVE "" CACHE FILEPATH "Offline BLAKE3 archive for the pinned commit")
file(MAKE_DIRECTORY "${blake3_dir}")
if(HIVEDB_BLAKE3_ARCHIVE)
    set(archive "${HIVEDB_BLAKE3_ARCHIVE}")
    file(SHA256 "${archive}" supplied)
    if(NOT supplied STREQUAL blake3_sha256)
        message(FATAL_ERROR "HIVEDB_BLAKE3_ARCHIVE SHA-256 mismatch")
    endif()
else()
    set(archive "${blake3_dir}/BLAKE3-${blake3_revision}.tar.gz")
    file(DOWNLOAD "https://codeload.github.com/BLAKE3-team/BLAKE3/tar.gz/${blake3_revision}"
         "${archive}" EXPECTED_HASH "SHA256=${blake3_sha256}" TLS_VERIFY ON TIMEOUT 120)
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${archive}")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${blake3_dir}" PATTERNS
     "BLAKE3-${blake3_revision}/c/blake3*.c" "BLAKE3-${blake3_revision}/c/blake3*.h"
     "BLAKE3-${blake3_revision}/LICENSE_*")
set(HIVEDB_BLAKE3_INCLUDE_DIR "${blake3_root}/c")

function(hivedb_blake3_check relative expected)
    set(path "${blake3_root}/${relative}")
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL expected OR IS_SYMLINK "${path}")
        message(FATAL_ERROR "Unexpected BLAKE3 source: ${relative}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
endfunction()

hivedb_blake3_check(c/blake3.c 0cd1d6aa002ac44cbf0b0cff5d3f23df3fd190fdc25dfc6d7f3de2afeffba5bd)
hivedb_blake3_check(c/blake3_avx2.c 8b3516a8e42d981a9868ef670b1698f6d10207283086bd810b11cdaac1aca8f1)
hivedb_blake3_check(c/blake3_avx512.c 46653e718211d883e56d5caa9ded6d9450f2f5b44ebfa81372b3c0be538e9e3c)
hivedb_blake3_check(c/blake3_dispatch.c a6cef5c497d95c8f7fcde6e1a8e140637f3260b31e911319e69cf5069459b635)
hivedb_blake3_check(c/blake3_neon.c 766c91fac5262292cb723d4512ca1652a43f3f7f80a5fedce71533dd7047ede3)
hivedb_blake3_check(c/blake3_portable.c 2bc25b0dad67b4329d0b49cfa075ab2b0d04e424addbddc4e9c389c52a192524)
hivedb_blake3_check(c/blake3_sse2.c 51194fff1b0e9cb79f4db6fc148a3b34f683ca6ec3a260d66166e0f7d5b7012e)
hivedb_blake3_check(c/blake3_sse41.c 1f38e2ca58aa59af094f492f1326957b423d7a25e32daaae159fcc1966949f58)
hivedb_blake3_check(c/blake3.h ca1e562d173c264c19b2a89d179f5fa94000966b6b8f4182b6682e136a8cbfdf)
hivedb_blake3_check(c/blake3_impl.h 65cf3597897090e8ded5968e3c26304a65b0091e8fabfa434c3d1a5eef29cb17)
hivedb_blake3_check(LICENSE_A2 00fcc7a934ddbc9ece2a7cc063ac788e284b703b1d705ccbba72d462aa97921e)
hivedb_blake3_check(LICENSE_A2LLVM a5695f57ea0c221e0e8b7d784ff774c35e88c3d3270353646a925880bb3492cc)
hivedb_blake3_check(LICENSE_CC0 a2010f343487d3f7618affe54f789f5487602331c0a8d03f49e9a7c547cf0499)
