# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

add_executable(fbmdr-bench bench.cpp)
target_link_libraries(fbmdr-bench PRIVATE fbmdr)
