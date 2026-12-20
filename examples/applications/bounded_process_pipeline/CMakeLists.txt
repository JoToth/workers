cmake_minimum_required(VERSION 3.25)
project(WorkersBoundedProcessPipeline LANGUAGES CXX)
find_package(Workers 1.0.0 EXACT CONFIG REQUIRED)
find_package(Threads REQUIRED)
if(NOT TARGET Workers::process OR NOT TARGET Workers::policy_launcher)
  message(FATAL_ERROR "Install Workers with WORKERS_ENABLE_PROCESS_RUNTIME=ON")
endif()
add_executable(bounded_process_pipeline main.cpp)
add_executable(bounded_process_pipeline_child child.cpp)
foreach(target bounded_process_pipeline bounded_process_pipeline_child)
  target_compile_features(${target} PRIVATE cxx_std_20)
  target_link_libraries(${target} PRIVATE Workers::process Threads::Threads)
endforeach()
enable_testing()
foreach(case cooperative policy)
  add_test(NAME ${case} COMMAND ${CMAKE_COMMAND}
    "-DAPP=$<TARGET_FILE:bounded_process_pipeline>" "-DCHILD=$<TARGET_FILE:bounded_process_pipeline_child>"
    "-DLAUNCHER=$<TARGET_FILE:Workers::policy_launcher>" "-DCASE=${case}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/acceptance.cmake")
  set_tests_properties(${case} PROPERTIES TIMEOUT 35)
endforeach()
add_test(NAME invalid-arguments COMMAND ${CMAKE_COMMAND}
  "-DAPP=$<TARGET_FILE:bounded_process_pipeline>" -DCASE=invalid-arguments
  -P "${CMAKE_CURRENT_SOURCE_DIR}/acceptance.cmake")
set_tests_properties(invalid-arguments PROPERTIES TIMEOUT 5)
