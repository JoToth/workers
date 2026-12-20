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

# Opt-in, runnable Linux process runtime example. Not built in the core default.
if (WORKERS_BUILD_EXAMPLES AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_example_process_echo_child process_echo_child.cpp)
  target_compile_features(workers_example_process_echo_child PRIVATE cxx_std_20)
  target_link_libraries(workers_example_process_echo_child PRIVATE Workers::process)
  workers_set_target_output(workers_example_process_echo_child examples)

  add_executable(workers_example_process_parent process_parent.cpp)
  target_compile_features(workers_example_process_parent PRIVATE cxx_std_20)
  target_link_libraries(workers_example_process_parent PRIVATE Workers::process)
  workers_set_target_output(workers_example_process_parent examples)
  add_dependencies(workers_example_process_parent workers_example_process_echo_child)
endif()

if (WORKERS_BUILD_EXAMPLES)
  add_executable(workers_example_worker_body worker_body.cpp)
  workers_set_target_output(workers_example_worker_body examples)
  target_link_libraries(workers_example_worker_body PRIVATE Workers::Workers)
  workers_copy_runtime_deps(workers_example_worker_body)

  add_executable(workers_example_thread_supervision thread_supervision.cpp)
  workers_set_target_output(workers_example_thread_supervision examples)
  target_link_libraries(workers_example_thread_supervision PRIVATE Workers::Workers)
  workers_copy_runtime_deps(workers_example_thread_supervision)
endif()

# Linux POSIX message queues: an application-level transport example, not a
# dependency of the Workers library or of the process runtime itself.
if (WORKERS_BUILD_EXAMPLES AND WORKERS_ENABLE_PROCESS_RUNTIME AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(workers_example_process_group_message_queue process_group_message_queue.cpp)
  workers_set_target_output(workers_example_process_group_message_queue examples)
  target_link_libraries(workers_example_process_group_message_queue PRIVATE Workers::Workers rt)
  workers_copy_runtime_deps(workers_example_process_group_message_queue)
endif()

if (WORKERS_BUILD_EXAMPLES AND WORKERS_ENABLE_MULTINODE AND WORKERS_ENABLE_MQTT)
  add_executable(workers_example_managed_mqtt managed_mqtt.cpp)
  workers_set_target_output(workers_example_managed_mqtt examples)
  target_link_libraries(workers_example_managed_mqtt PRIVATE Workers::Workers)
  workers_copy_runtime_deps(workers_example_managed_mqtt)
endif()
