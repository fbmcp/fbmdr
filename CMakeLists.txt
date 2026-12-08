# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.20)
project(fbmdr VERSION 3.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ------------------------------------------------------------------ options
option(FBMDR_NATIVE       "Optimize for the build machine (-march/-mcpu=native)" ON)
option(FBMDR_CURL         "Build the HTTP reporter and host HTTP helper (libcurl)" ON)
option(FBMDR_DUCKDB       "Build the DuckDB reporter" OFF)
set(FBMDR_DUCKDB_DIR "" CACHE PATH "Directory with duckdb.h and libduckdb (downloaded when empty)")
option(FBMDR_SANITIZE     "Build with AddressSanitizer + UBSan" OFF)
option(FBMDR_TSAN         "Build with ThreadSanitizer" OFF)
option(FBMDR_BUILD_TESTS  "Build tests" ON)
option(FBMDR_BUILD_BENCH  "Build benchmarks" ON)
option(FBMDR_BUILD_TOOLS  "Build fbmdr-cli and gen-data" ON)
option(FBMDR_BUILD_FUZZERS "Build the libFuzzer targets (clang only)" OFF)

include(GNUInstallDirs)
# Installed binaries find libfbmdr next to them (relocatable install).
if(APPLE)
    set(CMAKE_INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
elseif(UNIX)
    set(CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()

# ------------------------------------------------------------------ flags
if(WIN32)
    # windows.h (also pulled in by curl) must not define min/max macros: they break
    # std::numeric_limits<T>::max() and std::min/std::max.
    add_compile_definitions(NOMINMAX)
endif()
if(MSVC)
    add_compile_options(/W3 /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter)
    if(FBMDR_NATIVE)
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag("-march=native" FBMDR_HAS_MARCH_NATIVE)
        check_cxx_compiler_flag("-mcpu=native"  FBMDR_HAS_MCPU_NATIVE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64" AND FBMDR_HAS_MCPU_NATIVE)
            add_compile_options(-mcpu=native)
        elseif(FBMDR_HAS_MARCH_NATIVE)
            add_compile_options(-march=native)
        endif()
    endif()
endif()

if(FBMDR_SANITIZE AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
if(FBMDR_TSAN AND NOT MSVC)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()
include(cmake/FbmdrHardening.cmake)

# Fuzzing: coverage instrumentation for everything; the fuzz targets add the libFuzzer runtime (FBMDR_FUZZER_LINK).
if(FBMDR_BUILD_FUZZERS)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        # Apple clang ships no libFuzzer runtime: link Homebrew LLVM's, with the libc++ it was built against.
        file(GLOB FBMDR_FUZZER_RUNTIME /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a)
        if(NOT FBMDR_FUZZER_RUNTIME)
            message(FATAL_ERROR "libFuzzer runtime not found: brew install llvm")
        endif()
        list(GET FBMDR_FUZZER_RUNTIME 0 FBMDR_FUZZER_RUNTIME)
        add_compile_options(-fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp)
        set(FBMDR_FUZZER_LINK ${FBMDR_FUZZER_RUNTIME} -L/opt/homebrew/opt/llvm/lib/c++
            -Wl,-rpath,/opt/homebrew/opt/llvm/lib/c++)
    else()
        add_compile_options(-fsanitize=fuzzer-no-link)
        set(FBMDR_FUZZER_LINK -fsanitize=fuzzer)
    endif()
endif()

# ------------------------------------------------------------------ vendor
add_library(fbmdr_sqlite OBJECT vendor/sqlite3/sqlite3.c)
target_include_directories(fbmdr_sqlite PUBLIC vendor/sqlite3)
target_compile_definitions(fbmdr_sqlite PUBLIC
    SQLITE_THREADSAFE=2 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_DQS=0
    SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1 SQLITE_USE_ALLOCA)
if(NOT MSVC)
    target_compile_options(fbmdr_sqlite PRIVATE -w)
endif()

add_library(fbmdr_miniz OBJECT vendor/miniz/miniz.c)
target_include_directories(fbmdr_miniz PUBLIC vendor/miniz)
target_compile_definitions(fbmdr_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES MINIZ_NO_ARCHIVE_APIS MINIZ_NO_STDIO MINIZ_NO_TIME)
if(NOT MSVC)
    target_compile_options(fbmdr_miniz PRIVATE -w)
endif()

# ------------------------------------------------------------------ license
# The offline license check (fbmcp-l FBM1 tokens). Compiled as C++20; its header
# (src/license/license.h) is C++17.
# Every build trusts only the real keys in src/license/pubkeys.generated.h.
string(TIMESTAMP FBMDR_BUILD_EPOCH_DEFAULT "%s" UTC)
set(FBMDR_BUILD_EPOCH "${FBMDR_BUILD_EPOCH_DEFAULT}" CACHE STRING
    "UTC build epoch seconds for the license clock-skew floor")
add_library(fbmdr_license OBJECT src/license/license.cpp src/license/ed25519_verify.cpp)
set_target_properties(fbmdr_license PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(fbmdr_license PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(fbmdr_license PRIVATE FBMDR_BUILD_SHARED FBMDR_BUILD_EPOCH=${FBMDR_BUILD_EPOCH})
set(FBMDR_OBFUSCATE_FLAGS "")
if(MSVC)
    list(APPEND FBMDR_OBFUSCATE_FLAGS /Oi /Ob1)
else()
    list(APPEND FBMDR_OBFUSCATE_FLAGS -O3 -fomit-frame-pointer -ffunction-sections -fdata-sections)
    if(NOT APPLE)
        include(CheckCXXCompilerFlag)
        check_cxx_compiler_flag("-fno-semantic-interposition" FBMDR_HAS_NO_SEMANTIC_INTERPOSITION)
        if(FBMDR_HAS_NO_SEMANTIC_INTERPOSITION)
            list(APPEND FBMDR_OBFUSCATE_FLAGS -fno-semantic-interposition)
        endif()
    endif()
endif()
set_source_files_properties(src/license/license.cpp src/license/ed25519_verify.cpp
    PROPERTIES COMPILE_OPTIONS "${FBMDR_OBFUSCATE_FLAGS}")

# ------------------------------------------------------------------ core
set(FBMDR_CORE_SOURCES
    src/core/log.cpp
    src/core/memory.cpp
    src/core/numbers.cpp
    src/core/threads.cpp
    src/core/mmap.cpp
    src/json/dom.cpp
    src/json/path.cpp
    src/json/mapper.cpp
    src/json/splitter.cpp
    src/encode/encode.cpp
    src/encode/file_writer.cpp
    src/encode/template.cpp
    src/encode/zip_writer.cpp
    src/schema.cpp
    src/batch.cpp
    src/config.cpp
    src/registry.cpp
    src/host_api.cpp
    src/http_client.cpp
    src/pipeline.cpp
    src/fbmdr.cpp
)

# Built-in reporters: every src/reporters/<name>/CMakeLists.txt calls
# fbmdr_add_reporter(). Adding a reporter needs no edit outside its folder.
set_property(GLOBAL PROPERTY FBMDR_REPORTER_NAMES "")
set_property(GLOBAL PROPERTY FBMDR_REPORTER_SOURCES "")
set_property(GLOBAL PROPERTY FBMDR_REPORTER_LIBS "")
set_property(GLOBAL PROPERTY FBMDR_REPORTER_DEFS "")
include(cmake/FbmdrReporter.cmake)
file(GLOB FBMDR_REPORTER_DIRS LIST_DIRECTORIES true ${CMAKE_CURRENT_SOURCE_DIR}/src/reporters/*)
list(SORT FBMDR_REPORTER_DIRS)
foreach(dir ${FBMDR_REPORTER_DIRS})
    if(EXISTS ${dir}/CMakeLists.txt)
        include(${dir}/CMakeLists.txt)
    endif()
endforeach()
get_property(FBMDR_REPORTER_NAMES   GLOBAL PROPERTY FBMDR_REPORTER_NAMES)
get_property(FBMDR_REPORTER_SOURCES GLOBAL PROPERTY FBMDR_REPORTER_SOURCES)
get_property(FBMDR_REPORTER_LIBS    GLOBAL PROPERTY FBMDR_REPORTER_LIBS)
get_property(FBMDR_REPORTER_DEFS    GLOBAL PROPERTY FBMDR_REPORTER_DEFS)
fbmdr_generate_reporter_list(${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_reporters.inc "${FBMDR_REPORTER_NAMES}")
message(STATUS "fbmdr built-in reporters: ${FBMDR_REPORTER_NAMES}")

add_library(fbmdr_objs OBJECT ${FBMDR_CORE_SOURCES} ${FBMDR_REPORTER_SOURCES})
target_include_directories(fbmdr_objs
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_definitions(fbmdr_objs PRIVATE FBMDR_BUILD_SHARED ${FBMDR_REPORTER_DEFS})
target_link_libraries(fbmdr_objs PRIVATE fbmdr_sqlite fbmdr_miniz)

find_package(Threads REQUIRED)
set(FBMDR_LINK_LIBS Threads::Threads ${CMAKE_DL_LIBS} ${FBMDR_REPORTER_LIBS})

if(FBMDR_CURL)
    find_package(CURL REQUIRED)
    target_compile_definitions(fbmdr_objs PRIVATE FBMDR_HAS_CURL=1)
    target_link_libraries(fbmdr_objs PRIVATE CURL::libcurl)
    list(APPEND FBMDR_LINK_LIBS CURL::libcurl)
endif()

set(FBMDR_ALL_OBJS $<TARGET_OBJECTS:fbmdr_objs> $<TARGET_OBJECTS:fbmdr_license> $<TARGET_OBJECTS:fbmdr_sqlite> $<TARGET_OBJECTS:fbmdr_miniz>)

# Shared library: the "core dll" plugins and applications load.
add_library(fbmdr SHARED ${FBMDR_ALL_OBJS})
target_include_directories(fbmdr PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(fbmdr PRIVATE ${FBMDR_LINK_LIBS})
set_target_properties(fbmdr PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})
if(MSVC)
    target_link_options(fbmdr PRIVATE $<$<CONFIG:Release>:/DEBUG:NONE /OPT:REF /OPT:ICF>)
elseif(APPLE)
    target_link_options(fbmdr PRIVATE $<$<CONFIG:Release>:-Wl,-x -Wl,-S -Wl,-dead_strip>)
else()
    target_link_options(fbmdr PRIVATE $<$<CONFIG:Release>:-Wl,-s -Wl,--gc-sections>)
endif()
add_library(fbmdr::fbmdr ALIAS fbmdr)

# Static library: used by tests (internals visible) and static embedding.
add_library(fbmdr_static STATIC ${FBMDR_ALL_OBJS})
target_include_directories(fbmdr_static
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(fbmdr_static PUBLIC ${FBMDR_LINK_LIBS})
set_target_properties(fbmdr_static PROPERTIES OUTPUT_NAME fbmdr_static)

# Header-only SDK for reporters (plugins do not link the core).
add_library(fbmdr_reporter_sdk INTERFACE)
target_include_directories(fbmdr_reporter_sdk INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
add_library(fbmdr::reporter_sdk ALIAS fbmdr_reporter_sdk)
set_target_properties(fbmdr_reporter_sdk PROPERTIES EXPORT_NAME reporter_sdk)

# ------------------------------------------------------------------ tools / tests
if(FBMDR_BUILD_TOOLS)
    add_executable(fbmdr-cli tools/fbmdr-cli/main.cpp)
    target_link_libraries(fbmdr-cli PRIVATE fbmdr)
    add_executable(gen-data tools/gen-data/main.cpp)
endif()

if(FBMDR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(FBMDR_BUILD_BENCH)
    add_subdirectory(bench)
endif()

if(FBMDR_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()

# ------------------------------------------------------------------ install
install(TARGETS fbmdr fbmdr_reporter_sdk EXPORT fbmdrTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES include/fbmdr.h include/fbmdr_reporter.h include/fbmdr.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(FBMDR_BUILD_TOOLS)
    install(TARGETS fbmdr-cli gen-data RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(EXPORT fbmdrTargets NAMESPACE fbmdr:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fbmdr)
include(CMakePackageConfigHelpers)
configure_package_config_file(cmake/fbmdrConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/fbmdrConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fbmdr)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/fbmdrConfigVersion.cmake COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fbmdrConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/fbmdrConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fbmdr)
