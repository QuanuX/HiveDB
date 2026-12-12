# Copyright (c) 2026 QuanuX
# SPDX-License-Identifier: AGPL-3.0-only
function(hivedb_test name)
    add_executable(hivedb_test_${name} ${name}.cpp)
    target_link_libraries(hivedb_test_${name} PRIVATE hivedb)
    add_test(NAME ${name} COMMAND hivedb_test_${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endfunction()

hivedb_test(reader)
hivedb_test(fix)

if(NOT HIVEDB_READER_ONLY)
    hivedb_test(records)
    add_test(NAME cli COMMAND "${CMAKE_COMMAND}" "-DHIVE=$<TARGET_FILE:hive>"
        "-DSESSION=$<TARGET_FILE:trading_session>"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli" -P "${CMAKE_CURRENT_SOURCE_DIR}/cli.cmake")
    set_tests_properties(cli PROPERTIES TIMEOUT 60)
    if(UNIX)
        hivedb_test(restart)
        hivedb_test(mirrored_writer)
        hivedb_test(mirror_partition)
    endif()
endif()
