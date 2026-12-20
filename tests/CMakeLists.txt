add_executable(workers_tests
  test_Message.cpp
  test_MpmcQueue.cpp
  test_Affinity.cpp
  test_ThreadPool.cpp
  test_Connector_Abstract.cpp
  test_Registry.cpp
  test_InprocConnector.cpp
)
workers_set_target_output(workers_tests tests)
target_link_libraries(workers_tests PRIVATE Workers Catch2::Catch2WithMain)
target_compile_features(workers_tests PRIVATE cxx_std_20)
target_compile_definitions(workers_tests PRIVATE
  WORKERS_ENABLE_STRESS_TESTS=$<BOOL:${WORKERS_ENABLE_STRESS_TESTS}>
  WORKERS_ENABLE_HEAVY_MATH_TESTS=$<BOOL:${WORKERS_ENABLE_HEAVY_MATH_TESTS}>
  WORKERS_ENABLE_BOOST_MP=$<BOOL:${WORKERS_ENABLE_BOOST_MP}>
)
add_test(NAME workers_tests COMMAND $<TARGET_FILE:workers_tests>)
set_tests_properties(workers_tests PROPERTIES TIMEOUT 180)
if (WIN32)
  add_custom_command(TARGET workers_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:Workers> $<TARGET_FILE_DIR:workers_tests>)
endif()

if (WORKERS_BUILD_STRESS)
  add_executable(workers_stress system_QueueStress.cpp system_ThreadPoolStress.cpp)
  workers_set_target_output(workers_stress tests)
  target_link_libraries(workers_stress PRIVATE Workers Catch2::Catch2WithMain)
  target_compile_features(workers_stress PRIVATE cxx_std_20)
  target_compile_definitions(workers_stress PRIVATE WORKERS_ENABLE_STRESS_TESTS=1)
  workers_copy_runtime_deps(workers_stress)
  add_test(NAME workers_stress COMMAND $<TARGET_FILE:workers_stress>)
  set_tests_properties(workers_stress PROPERTIES TIMEOUT 60 LABELS "stress")
endif()

# Native-Linux v1.0.0 TCP compatibility and hostile-input regression tests.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_MULTINODE AND WORKERS_ENABLE_TCP)
  add_executable(workers_tcp_coverage_tests test_TcpCoverage.cpp)
  workers_set_target_output(workers_tcp_coverage_tests tests)
  target_compile_features(workers_tcp_coverage_tests PRIVATE cxx_std_20)
  target_link_libraries(workers_tcp_coverage_tests PRIVATE Workers Catch2::Catch2WithMain)
  add_test(NAME workers_tcp_coverage_tests COMMAND $<TARGET_FILE:workers_tcp_coverage_tests>)
  set_tests_properties(workers_tcp_coverage_tests PROPERTIES TIMEOUT 15)

  add_executable(workers_tcp_regression_tests test_TcpRegression.cpp)
  workers_set_target_output(workers_tcp_regression_tests tests)
  target_compile_features(workers_tcp_regression_tests PRIVATE cxx_std_20)
  target_link_libraries(workers_tcp_regression_tests PRIVATE Workers Catch2::Catch2WithMain)
  add_test(NAME workers_tcp_regression_tests COMMAND $<TARGET_FILE:workers_tcp_regression_tests>)
  set_tests_properties(workers_tcp_regression_tests PROPERTIES TIMEOUT 30)
endif()

# Coverage-oriented behavior checks; no changes to production implementation.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_MULTINODE AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_coverage_contract_tests test_CoverageContracts.cpp)
  workers_set_target_output(workers_coverage_contract_tests tests)
  target_compile_features(workers_coverage_contract_tests PRIVATE cxx_std_20)
  target_link_libraries(workers_coverage_contract_tests PRIVATE Workers workers_process Catch2::Catch2WithMain)
  add_test(NAME workers_coverage_contract_tests COMMAND $<TARGET_FILE:workers_coverage_contract_tests>)
  set_tests_properties(workers_coverage_contract_tests PROPERTIES TIMEOUT 20)
endif()

# Linux-only, independently instrumented TCP source for deterministic --wrap
# fault injection. Production Workers shared-library code is not modified.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_MULTINODE AND WORKERS_ENABLE_TCP)
  add_executable(workers_tcp_syscall_fault_tests
    test_TcpFaultInjection.cpp
    ${PROJECT_SOURCE_DIR}/src/multinode/tcp_connector.cpp)
  workers_set_target_output(workers_tcp_syscall_fault_tests tests)
  target_compile_features(workers_tcp_syscall_fault_tests PRIVATE cxx_std_20)
  target_include_directories(workers_tcp_syscall_fault_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(workers_tcp_syscall_fault_tests PRIVATE
    WORKERS_ENABLE_MULTINODE=1 WORKERS_ENABLE_TCP=1)
  target_link_libraries(workers_tcp_syscall_fault_tests PRIVATE Workers Catch2::Catch2WithMain)
  target_link_options(workers_tcp_syscall_fault_tests PRIVATE
    -Wl,--wrap=bind -Wl,--wrap=listen -Wl,--wrap=connect -Wl,--wrap=accept -Wl,--wrap=_Znwm)
  add_test(NAME workers_tcp_syscall_fault_tests COMMAND $<TARGET_FILE:workers_tcp_syscall_fault_tests>)
  set_tests_properties(workers_tcp_syscall_fault_tests PROPERTIES TIMEOUT 20)
endif()

# v0.5.0 Domain Tree contract suite (real GREEN structural assertions).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_subdirectory(domain)
endif()

# v0.5.0-preview.17: genuine release qualification RED for clean installs,
# package discovery, optional process runtime and milestone documentation.
# This test intentionally runs independent CMake builds (no production changes).
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME workers_release_qualification_contract_tests
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/release/release_qualification_contract.sh"
      "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/release-qualification-work")
  set_tests_properties(workers_release_qualification_contract_tests PROPERTIES
    TIMEOUT 180 RUN_SERIAL TRUE)
  # Cheap runtime shell contract: a failed CTest must remain diagnosable even
  # when the caller captures only the tail of tests/qualification/coverage.sh output.
  add_test(NAME workers_coverage_failure_diagnostics_contract
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/release/coverage_failure_diagnostics_contract.sh"
      "${PROJECT_SOURCE_DIR}/tests/qualification/print_ctest_failures.sh"
      "${CMAKE_CURRENT_BINARY_DIR}/coverage-failure-diagnostics-work")
  set_tests_properties(workers_coverage_failure_diagnostics_contract PROPERTIES TIMEOUT 10)
  # Fail-closed reviewed candidate header inventory and hostile mutations.
  add_test(NAME workers_api_compatibility_header_contract
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/release/api_compatibility_header_contract.sh"
      $<TARGET_FILE:workers_evidence> "${PROJECT_SOURCE_DIR}/tests/compat/fixtures/reference-source.zip")
  set_tests_properties(workers_api_compatibility_header_contract PROPERTIES TIMEOUT 10)
  # Strictly audit instrumented production objects with absent .gcda data.
  # The five synthetic GCC fixtures include real executable code to prove
  # that missing counters cannot silently pass qualification.
  add_test(NAME workers_coverage_missing_gcda_contract
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/release/coverage_missing_gcda_contract.sh")
  set_tests_properties(workers_coverage_missing_gcda_contract PROPERTIES TIMEOUT 30)
  # Full qualifier must not report overall success based on its final Release
  # message alone, and must reject weakened soak/leak settings fail-closed.
  add_test(NAME workers_qualification_summary_contract
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/release/qualification_summary_contract.sh"
      "${PROJECT_SOURCE_DIR}/tests/qualification/qualification.sh" $<TARGET_FILE:workers_tsan_messaging>)
  set_tests_properties(workers_qualification_summary_contract PROPERTIES TIMEOUT 15)
endif()
