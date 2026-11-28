# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

set(FBMDR_TEST_TMP ${CMAKE_CURRENT_BINARY_DIR}/tmp)
file(MAKE_DIRECTORY ${FBMDR_TEST_TMP})

# Unit tests use internals, so they link the static library.
foreach(t core json)
    add_executable(test_${t} test_${t}.cpp)
    target_include_directories(test_${t} PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/vendor/miniz)
    target_compile_definitions(test_${t} PRIVATE MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_ARCHIVE_APIS MINIZ_NO_STDIO MINIZ_NO_TIME)
    target_link_libraries(test_${t} PRIVATE fbmdr_static)
    add_test(NAME ${t} COMMAND test_${t})
endforeach()

# Test plugins.
add_library(fbmdr_test_good_plugin MODULE plugins/good_plugin.cpp)
target_link_libraries(fbmdr_test_good_plugin PRIVATE fbmdr_reporter_sdk)
add_library(fbmdr_test_bad_abi MODULE plugins/bad_plugins.c)
target_compile_definitions(fbmdr_test_bad_abi PRIVATE BAD_ABI)
target_link_libraries(fbmdr_test_bad_abi PRIVATE fbmdr_reporter_sdk)
add_library(fbmdr_test_no_init MODULE plugins/bad_plugins.c)
target_link_libraries(fbmdr_test_no_init PRIVATE fbmdr_reporter_sdk)

# API tests use only the public C API against the shared core library.
add_executable(test_api test_api.cpp $<TARGET_OBJECTS:fbmdr_sqlite>)
target_include_directories(test_api PRIVATE ${PROJECT_SOURCE_DIR}/vendor/sqlite3)
target_link_libraries(test_api PRIVATE fbmdr Threads::Threads)
target_compile_definitions(test_api PRIVATE
    FBMDR_TEST_TMP="${FBMDR_TEST_TMP}"
    FBMDR_GOOD_PLUGIN="$<TARGET_FILE:fbmdr_test_good_plugin>"
    FBMDR_BAD_ABI_PLUGIN="$<TARGET_FILE:fbmdr_test_bad_abi>"
    FBMDR_NO_INIT_PLUGIN="$<TARGET_FILE:fbmdr_test_no_init>")
add_dependencies(test_api fbmdr_test_good_plugin fbmdr_test_bad_abi fbmdr_test_no_init)
add_test(NAME api COMMAND test_api)

# The C example doubles as a check that fbmdr.h is valid C11.
add_executable(example_report_c ${PROJECT_SOURCE_DIR}/examples/report.c)
set_target_properties(example_report_c PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(example_report_c PRIVATE fbmdr)
add_test(NAME example_c COMMAND example_report_c ${FBMDR_TEST_TMP})

# Integration tests driven by Python (standard library only).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND AND FBMDR_BUILD_TOOLS)
    add_test(NAME integration
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/integration.py
                --cli $<TARGET_FILE:fbmdr-cli> --gen $<TARGET_FILE:gen-data> --tmp ${FBMDR_TEST_TMP}
                --server ${CMAKE_CURRENT_SOURCE_DIR}/http_server.py
                --have-http $<IF:$<BOOL:${FBMDR_CURL}>,1,0>)
endif()

# C# examples (NativeAOT plugin + runtime registration). Needs the .NET SDK.
option(FBMDR_TEST_DOTNET "Build and run the C# examples as a test" OFF)
if(FBMDR_TEST_DOTNET AND Python3_FOUND AND FBMDR_BUILD_TOOLS)
    add_test(NAME dotnet_examples
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dotnet_examples.py
                --repo ${PROJECT_SOURCE_DIR} --cli $<TARGET_FILE:fbmdr-cli> --gen $<TARGET_FILE:gen-data>
                --libdir $<TARGET_FILE_DIR:fbmdr> --tmp ${FBMDR_TEST_TMP}/dotnet)
    set_tests_properties(dotnet_examples PROPERTIES TIMEOUT 900)
endif()
