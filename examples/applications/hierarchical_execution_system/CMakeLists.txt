cmake_minimum_required(VERSION 3.25)
project(WorkersHierarchicalExecutionSystem LANGUAGES CXX)
find_package(Workers 1.0.0 EXACT CONFIG REQUIRED)
add_executable(hierarchical_execution_system main.cpp)
target_compile_features(hierarchical_execution_system PRIVATE cxx_std_20)
target_link_libraries(hierarchical_execution_system PRIVATE Workers::Workers)
enable_testing()
foreach(case IN ITEMS baseline-control delegation resource-accounting supervised-lifecycle execution-binding unknown-option)
  add_test(NAME ${case} COMMAND ${CMAKE_COMMAND}
    "-DAPP=$<TARGET_FILE:hierarchical_execution_system>" "-DCASE=${case}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/acceptance.cmake")
  set_tests_properties(${case} PROPERTIES TIMEOUT 20)
endforeach()
