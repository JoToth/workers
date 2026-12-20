cmake_minimum_required(VERSION 3.25)
# The identical contract runs in regular CTest and as an independent installed consumer.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(WorkersSecurityConfigContract LANGUAGES CXX)
  find_package(Workers 1.0.0 EXACT CONFIG REQUIRED)
  enable_testing()
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/installed-artifacts.txt" CONTENT "$<TARGET_FILE:Workers::Workers>\n$<TARGET_FILE:Workers::process>\n")
endif()
get_filename_component(source_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_executable(workers_security_config_echo_child "${source_root}/tests/support/echo_child.cpp")
target_include_directories(workers_security_config_echo_child PRIVATE "${source_root}/src/process")
target_link_libraries(workers_security_config_echo_child PRIVATE Workers::process)
add_executable(workers_security_config_contract config_contract.cpp)
target_link_libraries(workers_security_config_contract PRIVATE Workers::Workers Workers::process)
foreach(target workers_security_config_echo_child workers_security_config_contract)
  target_compile_features(${target} PRIVATE cxx_std_20)
endforeach()
add_dependencies(workers_security_config_contract workers_security_config_echo_child)
add_test(NAME workers_security_config_contract COMMAND ${CMAKE_COMMAND}
  "-DPROBE=$<TARGET_FILE:workers_security_config_contract>"
  "-DECHO=$<TARGET_FILE:workers_security_config_echo_child>"
  "-DFIXTURES=${source_root}/tests/domain/tls_fixtures"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/run_cases.cmake")
set_tests_properties(workers_security_config_contract PROPERTIES TIMEOUT 90 LABELS "security;configuration")
