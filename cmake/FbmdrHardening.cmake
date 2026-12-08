# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# Exploit mitigations for every target. The library reads untrusted archives, logs or rows, so a memory bug in it
# should crash, not run code: stack canaries, checked libc calls, stack clash probes, a read-only relocation table
# and Control Flow Guard on Windows. They cost about 1% in the benchmarks. Off with FBMDR_HARDEN=OFF, and in sanitizer
# and fuzzer builds, which check more already.
option(FBMDR_HARDEN "Build with exploit mitigations (stack protector, FORTIFY_SOURCE, RELRO, CFG)" ON)

if(FBMDR_HARDEN AND NOT (FBMDR_SANITIZE OR FBMDR_TSAN) AND NOT FBMDR_BUILD_FUZZERS)
  include(CheckCXXCompilerFlag)
  if(MSVC)
    add_compile_options(/GS /guard:cf)
    add_link_options(/guard:cf /DYNAMICBASE /NXCOMPAT)
  else()
    add_compile_options(-fstack-protector-strong)
    check_cxx_compiler_flag("-fstack-clash-protection" FBMDR_HAS_STACK_CLASH)
    if(FBMDR_HAS_STACK_CLASH)
      add_compile_options(-fstack-clash-protection)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      # FORTIFY_SOURCE needs optimization; some distributions define it already.
      add_compile_options($<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE> $<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=2>)
      add_link_options(-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
    endif()
  endif()
endif()
