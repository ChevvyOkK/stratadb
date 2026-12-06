add_executable(stratadb_bench bench.cpp)
target_link_libraries(stratadb_bench PRIVATE stratadb)
strata_enable_warnings(stratadb_bench)
target_compile_definitions(stratadb_bench PRIVATE
  STRATA_BENCH_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
  STRATA_BENCH_BUILD_TYPE="$<CONFIG>")
