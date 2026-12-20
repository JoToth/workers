# New domain ownership contract: a separate CTest suite so all previously
# passing regression suites remain clearly visible during intentional RED.
add_executable(workers_domain_tree_contract_tests domain_tree_contract_tests.cpp)
target_compile_features(workers_domain_tree_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_tree_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_tree_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_tree_contract_tests tests)
add_test(NAME workers_domain_tree_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_tree_contract_tests>)
set_tests_properties(workers_domain_tree_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.3: intentional POL-01 capability-delegation RED suite.
# Kept separate from the 9 previously passing CTest groups.
add_executable(workers_domain_capability_contract_tests domain_capability_contract_tests.cpp)
target_compile_features(workers_domain_capability_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_capability_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_capability_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_capability_contract_tests tests)
add_test(NAME workers_domain_capability_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_capability_contract_tests>)
set_tests_properties(workers_domain_capability_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.5: RES-01/RES-03 intentionally failing resource-contract suite.
# Kept separate so the already GREEN ten CTest groups remain identifiable.
add_executable(workers_domain_resource_contract_tests domain_resource_contract_tests.cpp)
target_compile_features(workers_domain_resource_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_resource_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_resource_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_resource_contract_tests tests)
add_test(NAME workers_domain_resource_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_resource_contract_tests>)
set_tests_properties(workers_domain_resource_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.8: LC-01/LC-02/LC-03 Supervisor GREEN contract suite.
# Separate target keeps earlier CTest suites independently visible.
add_executable(workers_domain_supervisor_contract_tests domain_supervisor_contract_tests.cpp)
target_compile_features(workers_domain_supervisor_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_supervisor_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_supervisor_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_supervisor_contract_tests tests)
add_test(NAME workers_domain_supervisor_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_supervisor_contract_tests>)
set_tests_properties(workers_domain_supervisor_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.9: intentional EX-01/EX-02/EX-03 execution-binding RED.
# Independent CTest suite: all 12 existing groups remain independently visible.
add_executable(workers_domain_execution_binding_contract_tests domain_execution_binding_contract_tests.cpp)
target_compile_features(workers_domain_execution_binding_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_execution_binding_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_execution_binding_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_execution_binding_contract_tests tests)
add_test(NAME workers_domain_execution_binding_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_execution_binding_contract_tests>)
set_tests_properties(workers_domain_execution_binding_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.11: true behavioral RED for Supervisor-wide binding ownership.
# Existing execution-binding contract remains a separate, GREEN CTest target.
add_executable(workers_domain_binding_coordination_contract_tests domain_binding_coordination_contract_tests.cpp)
target_compile_features(workers_domain_binding_coordination_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_binding_coordination_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_binding_coordination_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_binding_coordination_contract_tests tests)
add_test(NAME workers_domain_binding_coordination_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_binding_coordination_contract_tests>)
set_tests_properties(workers_domain_binding_coordination_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.13: backend lifecycle bridge RED; production unchanged.
add_executable(workers_domain_backend_lifecycle_contract_tests domain_backend_lifecycle_contract_tests.cpp)
target_compile_features(workers_domain_backend_lifecycle_contract_tests PRIVATE cxx_std_20)
target_include_directories(workers_domain_backend_lifecycle_contract_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(workers_domain_backend_lifecycle_contract_tests PRIVATE Workers Catch2::Catch2WithMain)
workers_set_target_output(workers_domain_backend_lifecycle_contract_tests tests)
add_test(NAME workers_domain_backend_lifecycle_contract_tests
  COMMAND $<TARGET_FILE:workers_domain_backend_lifecycle_contract_tests>)
set_tests_properties(workers_domain_backend_lifecycle_contract_tests PROPERTIES TIMEOUT 30)

# v0.5.0-preview.15: intentional real backend integration RED.
# The ProcessWorker echo fixture exists only in Linux process-runtime builds.
if (TARGET workers_process_echo_child)
  add_executable(workers_domain_real_backend_integration_contract_tests
    domain_real_backend_integration_contract_tests.cpp)
  target_compile_features(workers_domain_real_backend_integration_contract_tests PRIVATE cxx_std_20)
  if (WORKERS_ENABLE_COVERAGE)
    target_compile_definitions(workers_domain_real_backend_integration_contract_tests PRIVATE
      WORKERS_REAL_BACKEND_COVERAGE_FAULT_CASES=1)
  endif()
  target_include_directories(workers_domain_real_backend_integration_contract_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(workers_domain_real_backend_integration_contract_tests PRIVATE
    ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>")
  target_link_libraries(workers_domain_real_backend_integration_contract_tests PRIVATE
    Workers workers_process Catch2::Catch2WithMain)
  add_dependencies(workers_domain_real_backend_integration_contract_tests workers_process_echo_child)
  workers_set_target_output(workers_domain_real_backend_integration_contract_tests tests)
  add_test(NAME workers_domain_real_backend_integration_contract_tests
    COMMAND $<TARGET_FILE:workers_domain_real_backend_integration_contract_tests>)
  set_tests_properties(workers_domain_real_backend_integration_contract_tests PROPERTIES TIMEOUT 45)
endif()

# v0.6.0-preview.1: intentional Linux Isolation Enforcement RED.
# A process-kind backend or a logical capability never attests sandboxing.
# Dedicated suite is isolated so all 17 v0.5.0 CTest groups remain visible.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_linux_isolation_contract_tests
    domain_linux_isolation_contract_tests.cpp)
  target_compile_features(workers_linux_isolation_contract_tests PRIVATE cxx_std_20)
  target_include_directories(workers_linux_isolation_contract_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(workers_linux_isolation_contract_tests PRIVATE
    Workers Catch2::Catch2WithMain)
  workers_set_target_output(workers_linux_isolation_contract_tests tests)
  add_test(NAME workers_linux_isolation_contract_tests
    COMMAND $<TARGET_FILE:workers_linux_isolation_contract_tests>)
  set_tests_properties(workers_linux_isolation_contract_tests PROPERTIES TIMEOUT 30)
endif()

# v0.6.0-preview.3 RED: independent, real-child Linux kernel enforcement.
# Positive tests MUST fail on unsupported hosts, never count refusal as sandbox proof.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_kernel_enforcement_probe_child kernel_enforcement_probe_child.cpp)
  target_compile_features(workers_kernel_enforcement_probe_child PRIVATE cxx_std_20)
  # The private root contains no host loader or shared libraries. The
  # independent child fixture must be a static ELF image.
  target_link_options(workers_kernel_enforcement_probe_child PRIVATE -static)
  # This standalone child is an independent kernel-observation fixture,
  # not the runtime under test. Its private root has no dynamic loader and its
  # seccomp probes intentionally exercise denied syscalls / SIGSYS. Sanitizer
  # runtimes would invalidate those observations, and libtsan cannot be linked
  # with -static. Disable instrumentation ONLY for this child fixture; the
  # Workers library and all Catch2 test executables remain instrumented.
  if (CMAKE_CXX_FLAGS MATCHES "-fsanitize=" OR
      CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize=")
    target_compile_options(workers_kernel_enforcement_probe_child PRIVATE
      -fno-sanitize=address,undefined,thread)
    target_link_options(workers_kernel_enforcement_probe_child PRIVATE
      -fno-sanitize=address,undefined,thread)
  endif()
  workers_set_target_output(workers_kernel_enforcement_probe_child tests)

  add_executable(workers_namespace_seccomp_enforcement_contract_tests
    domain_kernel_enforcement_contract_tests.cpp)
  target_compile_features(workers_namespace_seccomp_enforcement_contract_tests PRIVATE cxx_std_20)
  target_include_directories(workers_namespace_seccomp_enforcement_contract_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(workers_namespace_seccomp_enforcement_contract_tests PRIVATE
    KERNEL_PROBE_CHILD_PATH="$<TARGET_FILE:workers_kernel_enforcement_probe_child>")
  target_link_libraries(workers_namespace_seccomp_enforcement_contract_tests PRIVATE
    Workers Catch2::Catch2WithMain)
  add_dependencies(workers_namespace_seccomp_enforcement_contract_tests
    workers_kernel_enforcement_probe_child)
  workers_set_target_output(workers_namespace_seccomp_enforcement_contract_tests tests)
  add_test(NAME workers_namespace_seccomp_enforcement_contract_tests
    COMMAND $<TARGET_FILE:workers_namespace_seccomp_enforcement_contract_tests>)
  set_tests_properties(workers_namespace_seccomp_enforcement_contract_tests PROPERTIES
    TIMEOUT 75 LABELS "kernel-enforcement;security")
endif()

# v0.6.0-preview.5 RED: real-child private root / mount boundary contracts.
# A mere mount namespace or a selected-path tmpfs mask does NOT pass.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_private_root_mount_contract_tests
    domain_private_root_mount_contract_tests.cpp)
  target_compile_features(workers_private_root_mount_contract_tests PRIVATE cxx_std_20)
  target_include_directories(workers_private_root_mount_contract_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(workers_private_root_mount_contract_tests PRIVATE
    KERNEL_PROBE_CHILD_PATH="$<TARGET_FILE:workers_kernel_enforcement_probe_child>")
  target_link_libraries(workers_private_root_mount_contract_tests PRIVATE
    Workers Catch2::Catch2WithMain)
  if (WORKERS_ENABLE_COVERAGE)
    target_compile_definitions(workers_private_root_mount_contract_tests PRIVATE WORKERS_GCOV_CHILD_FLUSH=1)
  endif()
  add_dependencies(workers_private_root_mount_contract_tests
    workers_kernel_enforcement_probe_child)
  workers_set_target_output(workers_private_root_mount_contract_tests tests)
  add_test(NAME workers_private_root_mount_contract_tests
    COMMAND $<TARGET_FILE:workers_private_root_mount_contract_tests>)
  set_tests_properties(workers_private_root_mount_contract_tests PROPERTIES
    TIMEOUT 90 LABELS "private-root;security")
endif()

# v0.6.0-preview.7 RED: true cgroup v2 resource enforcement, not logical
# ResourceLimits or the presence of cgroup.controllers alone.
# Separate suite: all 20 previous CTest groups must remain independently GREEN.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_cgroup_v2_enforcement_contract_tests
    domain_cgroup_v2_enforcement_contract_tests.cpp)
  target_compile_features(workers_cgroup_v2_enforcement_contract_tests PRIVATE cxx_std_20)
  if (WORKERS_ENABLE_COVERAGE)
    target_compile_definitions(workers_cgroup_v2_enforcement_contract_tests PRIVATE
      WORKERS_CGROUP_COVERAGE_FAULT_CASES=1)
  endif()
  target_include_directories(workers_cgroup_v2_enforcement_contract_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_definitions(workers_cgroup_v2_enforcement_contract_tests PRIVATE
    KERNEL_PROBE_CHILD_PATH="$<TARGET_FILE:workers_kernel_enforcement_probe_child>")
  target_link_libraries(workers_cgroup_v2_enforcement_contract_tests PRIVATE
    Workers Catch2::Catch2WithMain)
  add_dependencies(workers_cgroup_v2_enforcement_contract_tests
    workers_kernel_enforcement_probe_child)
  workers_set_target_output(workers_cgroup_v2_enforcement_contract_tests tests)
  # Only the two-phase TSan runner enables this test-only selection. The
  # exact combined namespace/seccomp/cgroup case is required in its separate
  # unsanitized kernel build. All other cgroup cases remain instrumented.
  option(WORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST
    "Run combined namespace/exec case in the mandatory separate TSan kernel gate" OFF)
  if (WORKERS_TSAN_SPLIT_COMBINED_KERNEL_TEST)
    if (NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize=thread" OR WORKERS_ENABLE_COVERAGE)
      message(FATAL_ERROR "Combined-kernel split is only for the TSan runtime build")
    endif()
    add_test(NAME workers_cgroup_v2_enforcement_contract_tests
      COMMAND $<TARGET_FILE:workers_cgroup_v2_enforcement_contract_tests> "~[namespace-exec-kernel]")
  else()
    add_test(NAME workers_cgroup_v2_enforcement_contract_tests
      COMMAND $<TARGET_FILE:workers_cgroup_v2_enforcement_contract_tests>)
  endif()
  set_tests_properties(workers_cgroup_v2_enforcement_contract_tests PROPERTIES
    TIMEOUT 90 LABELS "cgroup-v2;kernel-enforcement;security")
endif()

# Real filesystem fixtures cover denial paths without privileged cgroup access.
if (WORKERS_ENABLE_COVERAGE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_cgroup_coverage_fault_contract cgroup_coverage_fault_contract.cpp)
  target_compile_features(workers_cgroup_coverage_fault_contract PRIVATE cxx_std_20)
  target_link_libraries(workers_cgroup_coverage_fault_contract PRIVATE Workers)
  workers_set_target_output(workers_cgroup_coverage_fault_contract tests)
  add_test(NAME workers_cgroup_coverage_fault_contract
    COMMAND $<TARGET_FILE:workers_cgroup_coverage_fault_contract>)
  set_tests_properties(workers_cgroup_coverage_fault_contract PROPERTIES TIMEOUT 15 LABELS "cgroup-v2;security")
endif()

# v0.8.0-dev Slice 01: a separate, deliberately failing behavioral RED.
# The production adapter itself is built into the core Workers shared object.
find_package(Threads REQUIRED)
add_executable(workers_message_admission_contract_tests message_admission_contract_tests.cpp multinode_message_identity_contract_tests.cpp)
target_compile_features(workers_message_admission_contract_tests PRIVATE cxx_std_20)
target_link_libraries(workers_message_admission_contract_tests PRIVATE Workers Catch2::Catch2WithMain Threads::Threads)
workers_set_target_output(workers_message_admission_contract_tests tests)
# GCC/libstdc++ can reuse stack addresses of destroyed, trivially destructible
# std::mutex objects across independent tests. TSan then retains stale lock
# graph edges. Separate non-TLS cases, keeping each complete case (including
# all its threads) instrumented. Keep the original in-process TLS group, so
# OpenSSL is initialized once as before. Audit exact counts and case names.
# Other builds retain the original in-process suite and timeout.
option(WORKERS_TSAN_ISOLATE_MESSAGING_CASES
  "Isolate non-TLS messaging cases and retain the full TSan TLS group" OFF)
if (WORKERS_TSAN_ISOLATE_MESSAGING_CASES)
  if (NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize=thread" OR WORKERS_ENABLE_COVERAGE OR
      NOT WORKERS_ENABLE_PROCESS_RUNTIME OR NOT WORKERS_BUILD_PROCESS_TESTS OR NOT WORKERS_ENABLE_TLS)
    message(FATAL_ERROR "Messaging isolation requires the full TSan-only build")
  endif()
  add_test(NAME workers_message_admission_contract_tests
    COMMAND $<TARGET_FILE:workers_tsan_messaging>
            $<TARGET_FILE:workers_message_admission_contract_tests> 308 74)
  set_tests_properties(workers_message_admission_contract_tests PROPERTIES TIMEOUT 300)
else()
  add_test(NAME workers_message_admission_contract_tests
    COMMAND $<TARGET_FILE:workers_message_admission_contract_tests>)
  set_tests_properties(workers_message_admission_contract_tests PROPERTIES TIMEOUT 20)
endif()

# Slice 11: exercise the optional real process boundary in the same suite.
if (WORKERS_ENABLE_PROCESS_RUNTIME AND WORKERS_BUILD_PROCESS_TESTS)
  target_sources(workers_message_admission_contract_tests PRIVATE process_message_identity_contract_tests.cpp)
  target_link_libraries(workers_message_admission_contract_tests PRIVATE Workers::process)
  target_compile_definitions(workers_message_admission_contract_tests PRIVATE
    ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>")
  add_dependencies(workers_message_admission_contract_tests workers_process_echo_child)
endif()

# Slice 17A: real loopback TCP and independently configured OpenSSL peer.
if (WORKERS_ENABLE_TLS)
  target_sources(workers_message_admission_contract_tests PRIVATE tls_channel_contract_tests.cpp)
  target_link_libraries(workers_message_admission_contract_tests PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(workers_message_admission_contract_tests PRIVATE
    WORKERS_TLS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tls_fixtures")
endif()

# v1.0.0 configuration boundary regressions, same source as installed consumer.
if(WORKERS_ENABLE_PROCESS_RUNTIME AND WORKERS_ENABLE_TLS)
  add_subdirectory(../security_config "${CMAKE_CURRENT_BINARY_DIR}/security_config")
endif()

# Slice 05a: production native bootstrap in a test-owned raw nested cgroup.
# No systemd dependency in this test: the existing delegated test environment
# supplies authorization, and the production component performs all bootstrap.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_bootstrap_contract_tests native_cgroup_bootstrap_contract.cpp)
  target_compile_features(workers_native_cgroup_bootstrap_contract_tests PRIVATE cxx_std_20)
  target_link_libraries(workers_native_cgroup_bootstrap_contract_tests PRIVATE Workers)
  if(WORKERS_ENABLE_COVERAGE)
    target_compile_definitions(workers_native_cgroup_bootstrap_contract_tests PRIVATE
      WORKERS_NATIVE_CGROUP_COVERAGE_CASES=1)
  endif()
  workers_set_target_output(workers_native_cgroup_bootstrap_contract_tests tests)
  add_test(NAME workers_native_cgroup_bootstrap_contract_tests
    COMMAND $<TARGET_FILE:workers_native_cgroup_bootstrap_contract_tests>)
  set_tests_properties(workers_native_cgroup_bootstrap_contract_tests PROPERTIES TIMEOUT 45 LABELS "cgroup-v2;security")
endif()

# Slice 05b3: exercise the unchanged accepted rollback consumer against the
# instrumented shared library. Give the unchanged suite its own fresh test
# scope: its outer runner must contain exactly the suite PID, not CTest.
# Test-only executable exports; no production interposers or preload.
# 05b3 regression: same consumer and fixture in the two sanitizer builds.
# Retain the historical CTest name to avoid changing the accepted coverage inventory.
if((WORKERS_ENABLE_COVERAGE OR CMAKE_CXX_FLAGS MATCHES "-fsanitize=(address,undefined|thread)( |$)")
    AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_rollback_coverage_contract
    ../release/native_cgroup_rollback/main.cpp
    ../release/native_cgroup_rollback/faults.cpp)
  target_compile_features(workers_native_cgroup_rollback_coverage_contract PRIVATE cxx_std_20)
  target_compile_options(workers_native_cgroup_rollback_coverage_contract PRIVATE -Wall -Wextra -Wpedantic)
  set_target_properties(workers_native_cgroup_rollback_coverage_contract PROPERTIES ENABLE_EXPORTS ON)
  target_link_libraries(workers_native_cgroup_rollback_coverage_contract PRIVATE Workers ${CMAKE_DL_LIBS})
  workers_set_target_output(workers_native_cgroup_rollback_coverage_contract tests)
  add_test(NAME workers_native_cgroup_rollback_coverage_contract
    COMMAND ${CMAKE_COMMAND} -E env WORKERS_QUALIFICATION_AUTO_FIXTURES=0
      "${PROJECT_SOURCE_DIR}/tests/qualification/run_with_delegated_cgroup.sh"
      $<TARGET_FILE:workers_native_cgroup_rollback_coverage_contract>)
  set_tests_properties(workers_native_cgroup_rollback_coverage_contract PROPERTIES
    TIMEOUT 90 RUN_SERIAL TRUE LABELS "cgroup-v2;security;rollback")
endif()

# 05c: actual Linux peer-credential transport, independent of cgroup access.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_owner_socket_contract
    ../release/native_cgroup_owner_socket/contract.cpp)
  target_compile_features(workers_native_cgroup_owner_socket_contract PRIVATE cxx_std_20)
  target_link_libraries(workers_native_cgroup_owner_socket_contract PRIVATE Workers Threads::Threads)
  workers_set_target_output(workers_native_cgroup_owner_socket_contract tests)
  add_test(NAME workers_native_cgroup_owner_socket_contract
    COMMAND $<TARGET_FILE:workers_native_cgroup_owner_socket_contract>)
  set_tests_properties(workers_native_cgroup_owner_socket_contract PROPERTIES TIMEOUT 20 LABELS "owner-launch;security")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_owner_launch_api_contract
    ../release/native_cgroup_owner_launch/api_contract.cpp)
  target_compile_features(workers_native_cgroup_owner_launch_api_contract PRIVATE cxx_std_20)
  target_link_libraries(workers_native_cgroup_owner_launch_api_contract PRIVATE Workers Threads::Threads)
  workers_set_target_output(workers_native_cgroup_owner_launch_api_contract tests)
  add_test(NAME workers_native_cgroup_owner_launch_api_contract
    COMMAND $<TARGET_FILE:workers_native_cgroup_owner_launch_api_contract>)
  set_tests_properties(workers_native_cgroup_owner_launch_api_contract PROPERTIES TIMEOUT 20 LABELS "owner-launch;security")
endif()

# 05c coverage: test-only thread-local syscall faults against the actual
# instrumented shared library, never installed or linked into production.
if(WORKERS_ENABLE_COVERAGE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_owner_socket_fault_contract
    ../release/native_cgroup_owner_socket/fault_contract.cpp)
  target_compile_features(workers_native_cgroup_owner_socket_fault_contract PRIVATE cxx_std_20)
  target_compile_options(workers_native_cgroup_owner_socket_fault_contract PRIVATE -Wall -Wextra -Wpedantic)
  set_target_properties(workers_native_cgroup_owner_socket_fault_contract PROPERTIES ENABLE_EXPORTS ON)
  target_link_libraries(workers_native_cgroup_owner_socket_fault_contract PRIVATE Workers Threads::Threads ${CMAKE_DL_LIBS})
  workers_set_target_output(workers_native_cgroup_owner_socket_fault_contract tests)
  add_test(NAME workers_native_cgroup_owner_socket_fault_contract
    COMMAND $<TARGET_FILE:workers_native_cgroup_owner_socket_fault_contract>)
  set_tests_properties(workers_native_cgroup_owner_socket_fault_contract PROPERTIES TIMEOUT 20 LABELS "owner-launch;security;coverage")
endif()

# 05c owner endpoint: one fixed owner operation, local authenticated transport.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_owner_server_contract
    ../release/native_cgroup_owner_server/contract.cpp)
  target_compile_features(workers_native_cgroup_owner_server_contract PRIVATE cxx_std_20)
  target_link_libraries(workers_native_cgroup_owner_server_contract PRIVATE Workers Threads::Threads)
  workers_set_target_output(workers_native_cgroup_owner_server_contract tests)
  add_test(NAME workers_native_cgroup_owner_server_contract
    COMMAND $<TARGET_FILE:workers_native_cgroup_owner_server_contract>)
  set_tests_properties(workers_native_cgroup_owner_server_contract PROPERTIES TIMEOUT 20 LABELS "owner-launch;security")
endif()

# Negative local syscall observations are coverage-specific, as for the client.
if(WORKERS_ENABLE_COVERAGE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERS_ENABLE_PROCESS_RUNTIME)
  add_executable(workers_native_cgroup_owner_server_fault_contract
    ../release/native_cgroup_owner_server/fault_contract.cpp)
  target_compile_features(workers_native_cgroup_owner_server_fault_contract PRIVATE cxx_std_20)
  set_target_properties(workers_native_cgroup_owner_server_fault_contract PROPERTIES ENABLE_EXPORTS ON)
  target_link_libraries(workers_native_cgroup_owner_server_fault_contract PRIVATE Workers ${CMAKE_DL_LIBS})
  workers_set_target_output(workers_native_cgroup_owner_server_fault_contract tests)
  add_test(NAME workers_native_cgroup_owner_server_fault_contract
    COMMAND $<TARGET_FILE:workers_native_cgroup_owner_server_fault_contract>)
  set_tests_properties(workers_native_cgroup_owner_server_fault_contract PROPERTIES TIMEOUT 20 LABELS "owner-launch;security;coverage")
endif()
