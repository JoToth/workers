if (WORKERS_BUILD_BENCHMARKS)

  option(WORKERS_USE_BOOST_MP "Use Boost.Multiprecision for math examples" OFF)

  add_executable(workers_bench_pi_leibniz_virtual_workers pi_leibniz_virtual_workers.cpp)
  workers_set_target_output(workers_bench_pi_leibniz_virtual_workers benchmarks)
  target_link_libraries(workers_bench_pi_leibniz_virtual_workers PRIVATE Workers)
  workers_copy_runtime_deps(workers_bench_pi_leibniz_virtual_workers)

  add_executable(workers_bench_e_euler_virtual_workers e_euler_virtual_workers.cpp)
  workers_set_target_output(workers_bench_e_euler_virtual_workers benchmarks)
  target_link_libraries(workers_bench_e_euler_virtual_workers PRIVATE Workers)
  workers_copy_runtime_deps(workers_bench_e_euler_virtual_workers)

  if (WORKERS_USE_BOOST_MP)
    target_compile_definitions(workers_bench_pi_leibniz_virtual_workers PRIVATE WORKERS_USE_BOOST_MP=1)
    target_compile_definitions(workers_bench_e_euler_virtual_workers PRIVATE WORKERS_USE_BOOST_MP=1)
  endif()

endif()
