add_executable(bench_commit bench_commit.cpp)
set_target_properties(bench_commit PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_link_libraries(bench_commit PRIVATE
  vesta_warnings vesta_storage vesta_session vesta_fs vesta_metrics
  benchmark::benchmark_main Threads::Threads)

file(GLOB_RECURSE vesta_bench_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*_bench.cpp)
if(vesta_bench_sources)
  add_executable(vesta_bench ${vesta_bench_sources})
  target_link_libraries(vesta_bench PRIVATE vesta_warnings vesta_storage vesta_wal vesta_fs benchmark::benchmark_main)
endif()

add_executable(sim_runner sim_runner.cpp)
set_target_properties(sim_runner PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_include_directories(sim_runner PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(sim_runner PRIVATE vesta_warnings vesta_cache vesta_storage vesta_session vesta_fs vesta_metrics vesta_json)

add_executable(bench_latency bench_latency.cpp)
set_target_properties(bench_latency PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_link_libraries(bench_latency PRIVATE
  vesta_warnings vesta_storage vesta_session vesta_fs vesta_metrics Threads::Threads)
