include(FetchContent)
# doctest's own CMakeLists is outdated for CMake 4, and we only need the header,
# so download without configuring and expose it as an interface target.
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.11
  SOURCE_SUBDIR no-cmake-here)
FetchContent_MakeAvailable(doctest)
add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
add_library(doctest::doctest ALIAS doctest)

add_executable(stratadb_tests
  test_main.cpp
  test_api.cpp
  test_crc_wal.cpp
  test_recovery.cpp
  test_table.cpp
  test_flush.cpp
  test_bloom_iter.cpp
  test_compaction.cpp
  test_concurrency.cpp
)
target_link_libraries(stratadb_tests PRIVATE stratadb doctest::doctest)
target_include_directories(stratadb_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
if(MSVC)
  target_compile_options(stratadb_tests PRIVATE /W4 /utf-8)
else()
  target_compile_options(stratadb_tests PRIVATE -Wall -Wextra)
endif()

add_test(NAME unit COMMAND stratadb_tests)
