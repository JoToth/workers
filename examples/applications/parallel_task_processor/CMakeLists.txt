cmake_minimum_required(VERSION 3.25)
project(WorkersParallelTaskProcessor LANGUAGES CXX)
find_package(Workers 1.0.0 EXACT CONFIG REQUIRED)
add_executable(parallel_task_processor main.cpp)
target_compile_features(parallel_task_processor PRIVATE cxx_std_20)
target_link_libraries(parallel_task_processor PRIVATE Workers::Workers)
enable_testing()
foreach(case IN ITEMS baseline-control deterministic-workload pinned-workload invalid-count unknown-option)
  add_test(NAME ${case} COMMAND ${CMAKE_COMMAND}
    "-DAPP=$<TARGET_FILE:parallel_task_processor>" "-DCASE=${case}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/acceptance.cmake")
  set_tests_properties(${case} PROPERTIES TIMEOUT 30)
endforeach()
