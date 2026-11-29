cmake_minimum_required(VERSION 3.20...4.20)

# ============================================================================
# Compiler Selection — MUST be before project()
# ============================================================================
if(NOT CMAKE_CROSSCOMPILING
    AND NOT DEFINED CMAKE_C_COMPILER
    AND NOT DEFINED CMAKE_CXX_COMPILER)
  find_program(_clang clang)
  find_program(_clangpp clang++)
  if(_clang AND _clangpp)
    set(CMAKE_C_COMPILER "${_clang}"
      CACHE FILEPATH "C compiler" FORCE)
    set(CMAKE_CXX_COMPILER "${_clangpp}"
      CACHE FILEPATH "C++ compiler" FORCE)
  endif()
  unset(_clang CACHE)
  unset(_clangpp CACHE)
endif()

project(einheit-cli
  LANGUAGES C CXX
  DESCRIPTION "Einheit Networks shared CLI framework"
  VERSION 0.0.1
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Nothing here is a C++20 module. With the scan on, Ninja runs
# clang-scan-deps over every source, and a toolchain without that tool
# (Debian's clang package does not ship it) fails before compiling.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_PARALLEL_LEVEL)
  set(CMAKE_BUILD_PARALLEL_LEVEL ""
    CACHE STRING
    "The maximum number of concurrent build processes."
    "Leave empty for no limit.")
endif()

# Detect and select fastest available ELF linker.
if(UNIX)
  set(_found_linker FALSE)
  foreach(_ld mold lld gold)
    execute_process(
      COMMAND "${CMAKE_COMMAND}" -E env LC_ALL=C which ${_ld}
      OUTPUT_VARIABLE _path
      RESULT_VARIABLE _res
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(_res EQUAL 0 AND _path)
      execute_process(
        COMMAND "${_path}" --version
        RESULT_VARIABLE _ld_works
        OUTPUT_QUIET ERROR_QUIET
      )
      if(_ld_works EQUAL 0)
        message(STATUS "Using linker: ${_ld} at ${_path}")
        set(CMAKE_EXE_LINKER_FLAGS
          "${CMAKE_EXE_LINKER_FLAGS} -fuse-ld=${_ld}")
        set(CMAKE_SHARED_LINKER_FLAGS
          "${CMAKE_SHARED_LINKER_FLAGS} -fuse-ld=${_ld}")
        set(CMAKE_MODULE_LINKER_FLAGS
          "${CMAKE_MODULE_LINKER_FLAGS} -fuse-ld=${_ld}")
        set(_found_linker TRUE)
        break()
      endif()
    endif()
  endforeach()

  if(NOT _found_linker)
    message(STATUS
      "No mold/lld/gold found; using default ld with "
      "-Wl,--start-group")
    set(CMAKE_EXE_LINKER_FLAGS
      "${CMAKE_EXE_LINKER_FLAGS} -Wl,--start-group")
  endif()
endif()

# Debug flag tuning.
if(CMAKE_BUILD_TYPE MATCHES Debug)
  message(STATUS "Debug mode detected. Adding debug-specific flags.")
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(CMAKE_C_FLAGS_DEBUG
      "${CMAKE_C_FLAGS_DEBUG} -O0 -g -fno-omit-frame-pointer")
    set(CMAKE_CXX_FLAGS_DEBUG
      "${CMAKE_CXX_FLAGS_DEBUG} -O0 -g -fno-omit-frame-pointer")

    find_program(LLDB_EXECUTABLE lldb)
    if(LLDB_EXECUTABLE)
      set(CMAKE_C_FLAGS_DEBUG
        "${CMAKE_C_FLAGS_DEBUG} -glldb")
      set(CMAKE_CXX_FLAGS_DEBUG
        "${CMAKE_CXX_FLAGS_DEBUG} -glldb")
      message(STATUS "LLDB detected. Adding -glldb.")
    endif()
  endif()
endif()

message(STATUS "Build system: ${CMAKE_GENERATOR}")
message(STATUS "C compiler:   ${CMAKE_C_COMPILER}")
message(STATUS "C++ compiler: ${CMAKE_CXX_COMPILER}")

# ============================================================================
# Sanitizers — the "prevent" half of crash safety (cli-harden gate)
# ============================================================================
# The null-schema crash (gap #5) was a SIGSEGV that no try/catch could
# catch. AddressSanitizer + UndefinedBehaviorSanitizer turn that whole
# bug class — null derefs, use-after-free, buffer overflows, signed
# overflow, misaligned access — into a hard test failure instead of a
# field crash. Enabled via the `asan` preset; the full suite must pass
# clean under it as part of the acceptance gate.
option(EINHEIT_SANITIZE
  "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
if(EINHEIT_SANITIZE)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR
      "EINHEIT_SANITIZE requires GCC or Clang")
  endif()
  message(STATUS "Sanitizers ON: address, undefined")
  # -fno-sanitize-recover=all: a UBSan finding aborts (non-zero exit)
  # so ctest actually fails instead of merely logging a warning.
  # Frame pointers + no inlining tunings keep backtraces readable.
  set(_einheit_san_flags
    -fsanitize=address,undefined
    -fno-sanitize-recover=all
    -fno-omit-frame-pointer)
  add_compile_options(${_einheit_san_flags})
  add_link_options(${_einheit_san_flags})
endif()

option(EINHEIT_BUILD_TESTS "Build the test suite" ON)
option(EINHEIT_BUILD_ADAPTERS "Build the product adapters" ON)
option(EINHEIT_NO_ZMQ
  "Build without ZMQ/CurveZMQ — embedded in-proc consumers that \
cross-compile without libzmq/libsodium" OFF)

# Third-party libraries.
include("cmake/3rd_party_libs/fetch.cmake")

# Framework sub-libraries.
include("cmake/lib_cli_protocol.cmake")
include("cmake/lib_cli_transport.cmake")
include("cmake/lib_cli_render.cmake")
include("cmake/lib_cli_core.cmake")

# Adapters.
if(EINHEIT_BUILD_ADAPTERS)
  add_subdirectory(adapters/example)
  add_subdirectory(adapters/hd_relay)
  add_subdirectory(adapters/takt)
endif()

# Binaries. The appliance binary links the bundled adapters, so it
# is only buildable when they are — a sub-build consumer that sets
# EINHEIT_BUILD_ADAPTERS=OFF links the framework libraries and
# ships its own main().
if(EINHEIT_BUILD_ADAPTERS)
  include("cmake/einheit_binary.cmake")
endif()

# Tests.
if(EINHEIT_BUILD_TESTS)
  enable_testing()
  include(CTest)
  add_subdirectory(tests)
endif()

# Install rules.
include("cmake/install.cmake")
