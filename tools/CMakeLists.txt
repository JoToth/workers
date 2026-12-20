if (NOT TARGET argtree::argtree)
  message(FATAL_ERROR "WORKERS_BUILD_CLI requires argtree::argtree; enable WORKERS_FETCH_ARGTREE or provide the target.")
endif()

add_executable(workers_cli workers_cli.cpp)
workers_set_target_output(workers_cli tools)
target_link_libraries(workers_cli PRIVATE Workers argtree::argtree)
target_compile_features(workers_cli PRIVATE cxx_std_20)
workers_copy_runtime_deps(workers_cli)
