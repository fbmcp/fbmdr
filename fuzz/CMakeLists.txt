# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# libFuzzer targets. They need clang: on Linux with its libFuzzer runtime (apt install libclang-rt-18-dev), on macOS
# Homebrew LLVM (brew install llvm):
#   cmake -B build-fuzz -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFBMDR_BUILD_FUZZERS=ON -DFBMDR_SANITIZE=ON \
#         -DFBMDR_NATIVE=OFF -DFBMDR_CURL=OFF -DFBMDR_BUILD_TESTS=OFF -DFBMDR_BUILD_BENCH=OFF -DFBMDR_BUILD_TOOLS=OFF
#   cmake --build build-fuzz
#   ./build-fuzz/fuzz/fbmdr_records_fuzzer -max_total_time=60 corpus/records
foreach(name config_fuzzer records_fuzzer)
  add_executable(fbmdr_${name} ${name}.cc)
  target_include_directories(fbmdr_${name} PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(fbmdr_${name} PRIVATE fbmdr_static ${FBMDR_FUZZER_LINK})
endforeach()
