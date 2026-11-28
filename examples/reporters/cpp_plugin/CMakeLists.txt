# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# Standalone project: builds a reporter plugin outside the fbmdr repository.
#
#   cmake -B build -DCMAKE_PREFIX_PATH=/where/fbmdr/is/installed
#   cmake --build build
#   fbmdr-cli -c report.json -i data.ndjson     (report.json references the plugin)
cmake_minimum_required(VERSION 3.20)
project(stats_reporter LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(fbmdr 0.1 REQUIRED)

# MODULE = a library meant for dlopen. The plugin needs only the headers:
# it does not link the core library.
add_library(stats_reporter MODULE stats_reporter.cpp)
target_link_libraries(stats_reporter PRIVATE fbmdr::reporter_sdk)
set_target_properties(stats_reporter PROPERTIES CXX_VISIBILITY_PRESET hidden)
