cmake_minimum_required(VERSION 3.20)
project(stratadb VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(STRATA_WERROR "Treat warnings as errors" ON)
option(STRATA_TSAN "Build with ThreadSanitizer (GCC/Clang)" OFF)
option(STRATA_FUZZ "Build libFuzzer targets (Clang only)" OFF)
option(STRATA_SANITIZE "Build with AddressSanitizer + UBSan (GCC/Clang)" OFF)

if(STRATA_FUZZ)
  # the library itself is instrumented too, so decoders are fuzzed under ASan/UBSan
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

if(STRATA_SANITIZE)
  if(MSVC)
    message(FATAL_ERROR "STRATA_SANITIZE is only supported with GCC/Clang")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

if(STRATA_TSAN)
  if(MSVC OR STRATA_SANITIZE)
    message(FATAL_ERROR "STRATA_TSAN needs GCC/Clang and cannot be combined with STRATA_SANITIZE")
  endif()
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

function(strata_enable_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    if(STRATA_WERROR)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
    if(STRATA_WERROR)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()

add_library(stratadb STATIC
  src/bloom.cpp
  src/crc32c.cpp
  src/db.cpp
  src/env_mem.cpp
  src/env_posix.cpp
  src/manifest.cpp
  src/status.cpp
  src/table.cpp
  src/wal.cpp
)
find_package(Threads REQUIRED)
target_include_directories(stratadb PUBLIC include)
target_include_directories(stratadb PRIVATE src)
target_link_libraries(stratadb PUBLIC Threads::Threads)
strata_enable_warnings(stratadb)
if(MSVC)
  target_compile_definitions(stratadb PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

enable_testing()
add_subdirectory(tests)
add_subdirectory(bench)
add_subdirectory(examples)

install(FILES LICENSE README.md DESTINATION .)
install(FILES docs/format.md docs/benchmarks.md DESTINATION docs)
install(FILES examples/basic.cpp examples/kvcli.cpp DESTINATION examples)
set(CPACK_PACKAGE_FILE_NAME "stratadb-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
include(CPack)

# Developer tools (also used by CI): fuzzer seed generator and the kill -9 crash harness.
add_executable(strata_seedgen tools/seedgen.cpp)
target_link_libraries(strata_seedgen PRIVATE stratadb)
target_include_directories(strata_seedgen PRIVATE src)
strata_enable_warnings(strata_seedgen)
if(UNIX)
  add_executable(strata_crash_harness tools/crash_harness.cpp)
  target_link_libraries(strata_crash_harness PRIVATE stratadb)
  strata_enable_warnings(strata_crash_harness)
  add_test(NAME crash_kill9 COMMAND strata_crash_harness 25)
endif()

if(STRATA_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "STRATA_FUZZ requires Clang with libFuzzer")
  endif()
  foreach(target wal sstable)
    add_executable(strata_fuzz_${target} fuzz/fuzz_${target}.cpp)
    target_include_directories(strata_fuzz_${target} PRIVATE src)
    target_link_libraries(strata_fuzz_${target} PRIVATE stratadb)
    target_compile_options(strata_fuzz_${target} PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    target_link_options(strata_fuzz_${target} PRIVATE -fsanitize=fuzzer,address,undefined)
  endforeach()
endif()
