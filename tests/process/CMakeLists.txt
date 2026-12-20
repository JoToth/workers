add_executable(workers_process_echo_child ${PROJECT_SOURCE_DIR}/tests/support/echo_child.cpp)
target_include_directories(workers_process_echo_child PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_echo_child PRIVATE Workers::process)
workers_set_target_output(workers_process_echo_child tests)
if(WORKERS_BUILD_PROCESS_TESTS)
add_executable(workers_process_fd_probe fd_probe.cpp)
target_compile_features(workers_process_fd_probe PRIVATE cxx_std_20)
target_link_libraries(workers_process_fd_probe PRIVATE Workers::process)
workers_set_target_output(workers_process_fd_probe tests)
add_executable(workers_process_tests process_tests.cpp)
target_compile_features(workers_process_tests PRIVATE cxx_std_20)
target_link_libraries(workers_process_tests PRIVATE Workers::process Catch2::Catch2WithMain)
target_compile_definitions(workers_process_tests PRIVATE ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>" FD_PROBE_PATH="$<TARGET_FILE:workers_process_fd_probe>")
add_dependencies(workers_process_tests workers_process_echo_child workers_process_fd_probe)
workers_set_target_output(workers_process_tests tests)
add_test(NAME workers_process_tests COMMAND $<TARGET_FILE:workers_process_tests>)
set_tests_properties(workers_process_tests PROPERTIES TIMEOUT 45)

# v0.7.0 ProcessPool contracts: Slices 01–15 GREEN and REFACTOR verified on
# maintainer host (25/25 CTest, 2015/2015 production executable lines).
# Slice 16 GREEN candidate: genuine Catch2 RED verified by maintainer host
# (36/37 ProcessPool PASS, only reaping assertion fails); local focused
# 41/41 PASS (offline test fixture), full 25/25 Catch2 + 100% pending host.
# Includes live subtree teardown, in-flight admission race, repeat teardown,
# and unrelated subtree denial with real OS child observations.
add_executable(workers_process_pool_contract_tests process_pool_contract_tests.cpp)
target_compile_features(workers_process_pool_contract_tests PRIVATE cxx_std_20)
target_link_libraries(workers_process_pool_contract_tests PRIVATE Workers Workers::process Catch2::Catch2WithMain)
target_compile_definitions(workers_process_pool_contract_tests PRIVATE ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>")
add_dependencies(workers_process_pool_contract_tests workers_process_echo_child)
workers_set_target_output(workers_process_pool_contract_tests tests)
add_test(NAME workers_process_pool_contract_tests
  COMMAND $<TARGET_FILE:workers_process_pool_contract_tests>)
# Includes a deliberate 900 ms READY handshake twice in the asynchronous
# recovery regression, in addition to the preexisting lifecycle cases.
set_tests_properties(workers_process_pool_contract_tests PROPERTIES TIMEOUT 25)

# Test-only ELF linker fault injection: no production injection API or runtime hooks.
# --wrap redirects calls from the linked static process library exclusively in
# this test executable; all other test executables and production remain untouched.
add_executable(workers_process_syscall_fault_tests protocol_fault_injection_tests.cpp)
target_compile_definitions(workers_process_syscall_fault_tests PRIVATE ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>")
add_dependencies(workers_process_syscall_fault_tests workers_process_echo_child)
target_compile_features(workers_process_syscall_fault_tests PRIVATE cxx_std_20)
target_include_directories(workers_process_syscall_fault_tests PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(workers_process_syscall_fault_tests PRIVATE Workers::process Catch2::Catch2WithMain)
target_link_options(workers_process_syscall_fault_tests PRIVATE "LINKER:--wrap=poll" "LINKER:--wrap=send" "LINKER:--wrap=recv" "LINKER:--wrap=waitpid" "LINKER:--wrap=socketpair" "LINKER:--wrap=_Znwm" "LINKER:--wrap=pthread_mutex_lock" "LINKER:--wrap=_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE")
workers_set_target_output(workers_process_syscall_fault_tests tests)
add_test(NAME workers_process_syscall_fault_tests COMMAND $<TARGET_FILE:workers_process_syscall_fault_tests>)
set_tests_properties(workers_process_syscall_fault_tests PROPERTIES TIMEOUT 15)
endif()

# Separate executable intentionally starts with fd 0 and fd 1 closed.
# This exercises both rare spawn file-actions addclose branches without
# modifying the Catch2 runner's descriptors or using fork/_exit for coverage.
add_executable(workers_process_low_fd_coverage_probe low_fd_coverage_probe.cpp)
target_compile_features(workers_process_low_fd_coverage_probe PRIVATE cxx_std_20)
target_link_libraries(workers_process_low_fd_coverage_probe PRIVATE Workers::process)
workers_set_target_output(workers_process_low_fd_coverage_probe tests)
add_dependencies(workers_process_low_fd_coverage_probe workers_process_echo_child)
add_test(NAME workers_process_low_fd_coverage_probe
  COMMAND $<TARGET_FILE:workers_process_low_fd_coverage_probe> $<TARGET_FILE:workers_process_echo_child>)
set_tests_properties(workers_process_low_fd_coverage_probe PROPERTIES TIMEOUT 10)

# Dedicated Linux-only lifecycle soak test, enabled only for stress builds.
# Keep it out of the regular 8-suite CTest/coverage gate.
if (WORKERS_BUILD_STRESS)
  add_executable(workers_process_lifecycle_stress lifecycle_stress.cpp)
  target_compile_features(workers_process_lifecycle_stress PRIVATE cxx_std_20)
  target_link_libraries(workers_process_lifecycle_stress PRIVATE Workers::process)
  target_compile_definitions(workers_process_lifecycle_stress PRIVATE
    ECHO_CHILD_PATH="$<TARGET_FILE:workers_process_echo_child>")
  add_dependencies(workers_process_lifecycle_stress workers_process_echo_child)
  workers_set_target_output(workers_process_lifecycle_stress tests)
  add_test(NAME workers_process_lifecycle_stress
    COMMAND $<TARGET_FILE:workers_process_lifecycle_stress> 5)
  set_tests_properties(workers_process_lifecycle_stress PROPERTIES
    TIMEOUT 75 LABELS "stress;process-lifecycle")
endif()

# Test-script contract: auto-delegation is mandatory for the Linux coverage
# entrypoint, and an invalid scope must never be treated as a successful run.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME workers_coverage_auto_cgroup_contract
    COMMAND bash "${PROJECT_SOURCE_DIR}/tests/qualification/test_coverage_auto_scope.sh")
  set_tests_properties(workers_coverage_auto_cgroup_contract PROPERTIES TIMEOUT 10)
endif()

# R02a: real spawn/IPC admission and capacity recovery, no test-only library hooks.
add_executable(workers_process_bounded_admission_contract bounded_admission_contract.cpp)
target_compile_features(workers_process_bounded_admission_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_bounded_admission_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_bounded_admission_contract PRIVATE Workers::process)
workers_set_target_output(workers_process_bounded_admission_contract tests)
add_test(NAME workers_process_bounded_admission_contract COMMAND $<TARGET_FILE:workers_process_bounded_admission_contract>)
set_tests_properties(workers_process_bounded_admission_contract PROPERTIES TIMEOUT 120)

# R02b: independently configurable limits, no test-only library hooks.
add_executable(workers_process_ipc_limits_contract ipc_limits_contract.cpp)
target_compile_features(workers_process_ipc_limits_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_ipc_limits_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_ipc_limits_contract PRIVATE Workers::process)
workers_set_target_output(workers_process_ipc_limits_contract tests)
add_test(NAME workers_process_ipc_limits_contract COMMAND $<TARGET_FILE:workers_process_ipc_limits_contract>)
set_tests_properties(workers_process_ipc_limits_contract PROPERTIES TIMEOUT 120)

# R02c: previously accepted installed-consumer IPC edge contracts.
find_package(Threads REQUIRED)
add_executable(workers_process_ipc_edges_contract ipc_edges_contract.cpp)
target_compile_features(workers_process_ipc_edges_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_ipc_edges_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_ipc_edges_contract PRIVATE Workers::process Threads::Threads)
workers_set_target_output(workers_process_ipc_edges_contract tests)
add_test(NAME workers_process_ipc_edges_contract COMMAND $<TARGET_FILE:workers_process_ipc_edges_contract>)
set_tests_properties(workers_process_ipc_edges_contract PROPERTIES TIMEOUT 90)

# R02d: internal terminal publication contract, no runtime injection hooks.
add_executable(workers_process_pending_completion_contract pending_completion_contract.cpp)
target_compile_features(workers_process_pending_completion_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_pending_completion_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_pending_completion_contract PRIVATE Workers::process Threads::Threads)
workers_set_target_output(workers_process_pending_completion_contract tests)
add_test(NAME workers_process_pending_completion_contract COMMAND $<TARGET_FILE:workers_process_pending_completion_contract>)
set_tests_properties(workers_process_pending_completion_contract PROPERTIES TIMEOUT 30)

# R03a: explicit hard cancellation against a real IPC child fixture.
add_executable(workers_process_hard_cancel_contract hard_cancel_contract.cpp)
target_compile_features(workers_process_hard_cancel_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_hard_cancel_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_hard_cancel_contract PRIVATE Workers::process Threads::Threads)
workers_set_target_output(workers_process_hard_cancel_contract tests)
add_test(NAME workers_process_hard_cancel_contract COMMAND $<TARGET_FILE:workers_process_hard_cancel_contract>)
set_tests_properties(workers_process_hard_cancel_contract PROPERTIES TIMEOUT 90)

# R03b: opt-in response deadline consequence and bounded late replies.
add_executable(workers_process_timeout_action_contract timeout_action_contract.cpp)
target_compile_features(workers_process_timeout_action_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_timeout_action_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_timeout_action_contract PRIVATE Workers::process Threads::Threads)
workers_set_target_output(workers_process_timeout_action_contract tests)
add_test(NAME workers_process_timeout_action_contract COMMAND $<TARGET_FILE:workers_process_timeout_action_contract>)
set_tests_properties(workers_process_timeout_action_contract PROPERTIES TIMEOUT 90)

# R03c: opt-in cooperative cancellation and serialized local IPC writes.
add_executable(workers_process_cooperative_cancel_contract cooperative_cancel_contract.cpp)
target_compile_features(workers_process_cooperative_cancel_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_cooperative_cancel_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_cooperative_cancel_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_cooperative_cancel_contract PRIVATE "LINKER:--wrap=send")
workers_set_target_output(workers_process_cooperative_cancel_contract tests)
add_test(NAME workers_process_cooperative_cancel_contract COMMAND $<TARGET_FILE:workers_process_cooperative_cancel_contract>)
set_tests_properties(workers_process_cooperative_cancel_contract PROPERTIES TIMEOUT 90)

# R03d: opt-in TERM grace and mandatory cleanup of a locally owned child.
add_executable(workers_process_shutdown_escalation_contract shutdown_escalation_contract.cpp)
target_compile_features(workers_process_shutdown_escalation_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_shutdown_escalation_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_shutdown_escalation_contract PRIVATE Workers::process Threads::Threads)
workers_set_target_output(workers_process_shutdown_escalation_contract tests)
add_test(NAME workers_process_shutdown_escalation_contract COMMAND $<TARGET_FILE:workers_process_shutdown_escalation_contract>)
set_tests_properties(workers_process_shutdown_escalation_contract PROPERTIES TIMEOUT 90)

# R03e: preserve actual wait status at the owned child's hard-stop boundary.
add_executable(workers_process_termination_observation_contract termination_observation_contract.cpp)
target_compile_features(workers_process_termination_observation_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_termination_observation_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_termination_observation_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_termination_observation_contract PRIVATE "LINKER:--wrap=kill")
workers_set_target_output(workers_process_termination_observation_contract tests)
add_test(NAME workers_process_termination_observation_contract COMMAND $<TARGET_FILE:workers_process_termination_observation_contract>)
set_tests_properties(workers_process_termination_observation_contract PROPERTIES TIMEOUT 20)

# R03f: observe direct child exit while the local IPC peer remains open.
add_executable(workers_process_independent_exit_contract independent_exit_contract.cpp)
target_compile_features(workers_process_independent_exit_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_independent_exit_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_independent_exit_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_independent_exit_contract PRIVATE "LINKER:--wrap=socketpair" "LINKER:--wrap=waitpid")
workers_set_target_output(workers_process_independent_exit_contract tests)
add_test(NAME workers_process_independent_exit_contract COMMAND $<TARGET_FILE:workers_process_independent_exit_contract>)
set_tests_properties(workers_process_independent_exit_contract PROPERTIES TIMEOUT 20)

# R03g: terminal ownership-loss handling; all injected events refer to own child.
add_executable(workers_process_ownership_loss_contract ownership_loss_contract.cpp)
target_compile_features(workers_process_ownership_loss_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_ownership_loss_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_ownership_loss_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_ownership_loss_contract PRIVATE "LINKER:--wrap=posix_spawn" "LINKER:--wrap=socketpair" "LINKER:--wrap=waitpid" "LINKER:--wrap=kill")
workers_set_target_output(workers_process_ownership_loss_contract tests)
add_test(NAME workers_process_ownership_loss_contract COMMAND $<TARGET_FILE:workers_process_ownership_loss_contract>)
set_tests_properties(workers_process_ownership_loss_contract PROPERTIES TIMEOUT 20)

# R03h: deterministic live IPC duplicate before caller collection.
add_executable(workers_process_duplicate_completion_contract duplicate_completion_contract.cpp)
target_compile_features(workers_process_duplicate_completion_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_duplicate_completion_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_duplicate_completion_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_duplicate_completion_contract PRIVATE "LINKER:--wrap=send")
workers_set_target_output(workers_process_duplicate_completion_contract tests)
add_test(NAME workers_process_duplicate_completion_contract COMMAND $<TARGET_FILE:workers_process_duplicate_completion_contract>)
set_tests_properties(workers_process_duplicate_completion_contract PROPERTIES TIMEOUT 30)

# R03h: periodic exit observation while the own local IPC stream makes progress.
add_executable(workers_process_active_exit_contract active_exit_contract.cpp)
target_compile_features(workers_process_active_exit_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_active_exit_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_active_exit_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_active_exit_contract PRIVATE "LINKER:--wrap=socketpair" "LINKER:--wrap=recv")
workers_set_target_output(workers_process_active_exit_contract tests)
add_test(NAME workers_process_active_exit_contract COMMAND $<TARGET_FILE:workers_process_active_exit_contract>)
set_tests_properties(workers_process_active_exit_contract PROPERTIES TIMEOUT 20)

# R03i: public child channel, including cooperative cancellation.
add_executable(workers_process_child_channel_contract child_channel_contract.cpp)
target_compile_features(workers_process_child_channel_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_child_channel_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_child_channel_contract PRIVATE "LINKER:--wrap=send" "LINKER:--wrap=recv" "LINKER:--wrap=fcntl")
workers_set_target_output(workers_process_child_channel_contract tests)
add_test(NAME workers_process_child_channel_contract COMMAND $<TARGET_FILE:workers_process_child_channel_contract>)
set_tests_properties(workers_process_child_channel_contract PROPERTIES TIMEOUT 45)

# R03j: retain direct-child ownership across recoverable wait failures.
add_executable(workers_process_reap_recovery_contract reap_recovery_contract.cpp)
target_compile_features(workers_process_reap_recovery_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_reap_recovery_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_reap_recovery_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_reap_recovery_contract tests)
add_test(NAME workers_process_reap_recovery_contract COMMAND $<TARGET_FILE:workers_process_reap_recovery_contract>)
set_tests_properties(workers_process_reap_recovery_contract PROPERTIES TIMEOUT 20)

# R03k: denied hard stop must not lead to an unbounded blocking wait.
add_executable(workers_process_hard_stop_failure_contract hard_stop_failure_contract.cpp)
target_compile_features(workers_process_hard_stop_failure_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_hard_stop_failure_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_hard_stop_failure_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_hard_stop_failure_contract tests)
add_test(NAME workers_process_hard_stop_failure_contract COMMAND $<TARGET_FILE:workers_process_hard_stop_failure_contract>)
set_tests_properties(workers_process_hard_stop_failure_contract PROPERTIES TIMEOUT 20)

# R03l: explicit separate reap budget for direct-child shutdown.
add_executable(workers_process_reap_deadline_contract reap_deadline_contract.cpp)
target_compile_features(workers_process_reap_deadline_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_reap_deadline_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_reap_deadline_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_reap_deadline_contract tests)
add_test(NAME workers_process_reap_deadline_contract COMMAND $<TARGET_FILE:workers_process_reap_deadline_contract>)
set_tests_properties(workers_process_reap_deadline_contract PROPERTIES TIMEOUT 20)

# R03m: default reap budget for legacy/emergency and destructor first attempt.
add_executable(workers_process_automatic_reap_contract automatic_reap_contract.cpp)
target_compile_features(workers_process_automatic_reap_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_automatic_reap_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_automatic_reap_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_automatic_reap_contract tests)
add_test(NAME workers_process_automatic_reap_contract COMMAND $<TARGET_FILE:workers_process_automatic_reap_contract>)
set_tests_properties(workers_process_automatic_reap_contract PROPERTIES TIMEOUT 20)

# R03n: interrupted and nonterminal direct-child exit observations.
add_executable(workers_process_observation_recovery_contract observation_recovery_contract.cpp)
target_compile_features(workers_process_observation_recovery_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_observation_recovery_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_observation_recovery_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_observation_recovery_contract tests)
add_test(NAME workers_process_observation_recovery_contract COMMAND $<TARGET_FILE:workers_process_observation_recovery_contract>)
set_tests_properties(workers_process_observation_recovery_contract PROPERTIES TIMEOUT 20)

# R03o: refuse incompatible parent child-reaping dispositions before spawn.
add_executable(workers_process_reaping_precondition_contract reaping_precondition_contract.cpp)
target_compile_features(workers_process_reaping_precondition_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_reaping_precondition_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_reaping_precondition_contract PRIVATE "LINKER:--wrap=sigaction" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_reaping_precondition_contract tests)
add_test(NAME workers_process_reaping_precondition_contract COMMAND $<TARGET_FILE:workers_process_reaping_precondition_contract>)
set_tests_properties(workers_process_reaping_precondition_contract PROPERTIES TIMEOUT 20)

# R03p: serialize start with the entire public shutdown including receiver join.
add_executable(workers_process_lifecycle_serialization_contract lifecycle_serialization_contract.cpp)
target_compile_features(workers_process_lifecycle_serialization_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_lifecycle_serialization_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_lifecycle_serialization_contract PRIVATE "LINKER:--wrap=pthread_mutex_lock" "LINKER:--wrap=pthread_mutex_unlock")
workers_set_target_output(workers_process_lifecycle_serialization_contract tests)
add_test(NAME workers_process_lifecycle_serialization_contract COMMAND $<TARGET_FILE:workers_process_lifecycle_serialization_contract>)
set_tests_properties(workers_process_lifecycle_serialization_contract PROPERTIES TIMEOUT 20)

# R03q: direct-child exit observation while the receiver cannot progress.
add_executable(workers_process_receiver_stall_contract receiver_stall_contract.cpp)
target_compile_features(workers_process_receiver_stall_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_receiver_stall_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_receiver_stall_contract PRIVATE "LINKER:--wrap=socketpair" "LINKER:--wrap=recv" "LINKER:--wrap=_ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE" "LINKER:--wrap=waitpid" "LINKER:--wrap=nanosleep")
workers_set_target_output(workers_process_receiver_stall_contract tests)
add_test(NAME workers_process_receiver_stall_contract COMMAND $<TARGET_FILE:workers_process_receiver_stall_contract>)
set_tests_properties(workers_process_receiver_stall_contract PROPERTIES TIMEOUT 20)

# R03s: preserve pool ownership when explicit cleanup cannot collect a child.
add_executable(workers_process_pool_cleanup_retry_contract pool_cleanup_retry_contract.cpp)
target_compile_features(workers_process_pool_cleanup_retry_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_pool_cleanup_retry_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_pool_cleanup_retry_contract PRIVATE "LINKER:--wrap=waitpid" "LINKER:--wrap=posix_spawn")
workers_set_target_output(workers_process_pool_cleanup_retry_contract tests)
add_test(NAME workers_process_pool_cleanup_retry_contract COMMAND $<TARGET_FILE:workers_process_pool_cleanup_retry_contract>)
set_tests_properties(workers_process_pool_cleanup_retry_contract PROPERTIES TIMEOUT 30)

# R03x: callback reservations drain lifecycle operations without holding mutexes.
add_executable(workers_process_callback_lifecycle_contract callback_lifecycle_contract.cpp)
target_compile_features(workers_process_callback_lifecycle_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_callback_lifecycle_contract PRIVATE Workers::process Workers Threads::Threads)
workers_set_target_output(workers_process_callback_lifecycle_contract tests)
add_test(NAME workers_process_callback_lifecycle_contract COMMAND $<TARGET_FILE:workers_process_callback_lifecycle_contract>)
set_tests_properties(workers_process_callback_lifecycle_contract PROPERTIES TIMEOUT 35)

# R04: real policy-backed IPC through the installed production helper.
add_executable(workers_process_policy_launch_contract installed_policy_launch/contract.cpp)
add_library(workers_process_policy_probe SHARED installed_policy_launch/preload.cpp)
target_compile_features(workers_process_policy_launch_contract PRIVATE cxx_std_20)
target_compile_features(workers_process_policy_probe PRIVATE cxx_std_20)
target_link_libraries(workers_process_policy_launch_contract PRIVATE Workers::process Threads::Threads ${CMAKE_DL_LIBS})
add_dependencies(workers_process_policy_launch_contract workers_policy_launcher workers_process_policy_probe)
# TSan requires unlimited RLIMIT_AS. Keep the parent and launcher instrumented,
# but observe the actual finite kernel limit in a separate test-only child.
# Compile the regular child protocol into that child without linking libtsan.
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=thread" OR CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize=thread")
  add_executable(workers_policy_resource_probe policy_resource_probe.cpp
    ${PROJECT_SOURCE_DIR}/src/process/protocol.cpp)
  target_compile_features(workers_policy_resource_probe PRIVATE cxx_std_20)
  target_include_directories(workers_policy_resource_probe PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_options(workers_policy_resource_probe PRIVATE -fno-sanitize=thread)
  target_link_options(workers_policy_resource_probe PRIVATE -fno-sanitize=thread)
  target_link_libraries(workers_policy_resource_probe PRIVATE Threads::Threads)
  workers_set_target_output(workers_policy_resource_probe tests)
  add_dependencies(workers_process_policy_launch_contract workers_policy_resource_probe)
  target_compile_definitions(workers_process_policy_launch_contract PRIVATE WORKERS_R04_RESOURCE_PROBE_PATH="$<TARGET_FILE:workers_policy_resource_probe>")
endif()

workers_set_target_output(workers_process_policy_launch_contract tests)
workers_set_target_output(workers_process_policy_probe tests)
add_test(NAME workers_process_policy_launch_contract COMMAND $<TARGET_FILE:workers_process_policy_launch_contract> $<TARGET_FILE:workers_policy_launcher> $<TARGET_FILE:workers_process_policy_probe>)
set_tests_properties(workers_process_policy_launch_contract PROPERTIES TIMEOUT 30)
add_test(NAME workers_policy_launcher_configuration_contract
  COMMAND $<TARGET_FILE:workers_launcher_contract> $<TARGET_FILE:workers_policy_launcher>)
set_tests_properties(workers_policy_launcher_configuration_contract PROPERTIES TIMEOUT 30)

# R04 final: explicit pre-spawn failures and real setup refusal.
add_executable(workers_process_policy_edge_contract policy_edge_contract.cpp)
target_compile_features(workers_process_policy_edge_contract PRIVATE cxx_std_20)
target_include_directories(workers_process_policy_edge_contract PRIVATE ${PROJECT_SOURCE_DIR}/src/process)
target_link_libraries(workers_process_policy_edge_contract PRIVATE Workers::process Threads::Threads)
target_link_options(workers_process_policy_edge_contract PRIVATE "LINKER:--wrap=_Znwm")
add_dependencies(workers_process_policy_edge_contract workers_policy_launcher)
workers_set_target_output(workers_process_policy_edge_contract tests)
add_test(NAME workers_process_policy_edge_contract COMMAND $<TARGET_FILE:workers_process_policy_edge_contract> $<TARGET_FILE:workers_policy_launcher>)
set_tests_properties(workers_process_policy_edge_contract PROPERTIES TIMEOUT 20)

# A second independently instrumented instance of the same launcher source,
# never installed. Only this fixture injects the allocation failure.
if(WORKERS_ENABLE_COVERAGE)
  add_executable(workers_policy_launcher_fault_fixture ${PROJECT_SOURCE_DIR}/src/process/policy_launcher.cpp policy_launcher_fault.cpp)
  target_compile_features(workers_policy_launcher_fault_fixture PRIVATE cxx_std_20)
  target_compile_definitions(workers_policy_launcher_fault_fixture PRIVATE WORKERS_POLICY_LAUNCHER_COVERAGE=1)
  target_link_libraries(workers_policy_launcher_fault_fixture PRIVATE Workers::process)
  target_link_options(workers_policy_launcher_fault_fixture PRIVATE "LINKER:--wrap=_Znwm")
  workers_set_target_output(workers_policy_launcher_fault_fixture tests)
  add_test(NAME workers_policy_launcher_failure_contract COMMAND $<TARGET_FILE:workers_launcher_contract> $<TARGET_FILE:workers_policy_launcher> $<TARGET_FILE:workers_policy_launcher_fault_fixture>)
  set_tests_properties(workers_policy_launcher_failure_contract PROPERTIES TIMEOUT 20)
endif()

# R05a: finite automatic supervision attempts; real installed-equivalent children.
add_executable(workers_process_restart_supervision_contract restart_supervision_contract.cpp)
target_compile_features(workers_process_restart_supervision_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_restart_supervision_contract PRIVATE Workers::process Workers Threads::Threads)
workers_set_target_output(workers_process_restart_supervision_contract tests)
add_test(NAME workers_process_restart_supervision_contract COMMAND $<TARGET_FILE:workers_process_restart_supervision_contract>)
set_tests_properties(workers_process_restart_supervision_contract PROPERTIES TIMEOUT 30)

# R05b: cause-aware automatic recovery, actual kernel wait status preserved.
add_executable(workers_process_restart_cause_contract restart_cause_contract.cpp)
target_compile_features(workers_process_restart_cause_contract PRIVATE cxx_std_20)
target_link_libraries(workers_process_restart_cause_contract PRIVATE Workers::process Workers Threads::Threads)
workers_set_target_output(workers_process_restart_cause_contract tests)
add_test(NAME workers_process_restart_cause_contract COMMAND $<TARGET_FILE:workers_process_restart_cause_contract>)
set_tests_properties(workers_process_restart_cause_contract PROPERTIES TIMEOUT 30)

# U17a: independent application IPC endpoints across the isolation exec boundary.
add_executable(workers_isolation_ipc_child isolation_ipc_child.cpp)
target_compile_features(workers_isolation_ipc_child PRIVATE cxx_std_20)
target_link_options(workers_isolation_ipc_child PRIVATE -static)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=" OR CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize=")
  target_compile_options(workers_isolation_ipc_child PRIVATE -fno-sanitize=address,undefined,thread)
  target_link_options(workers_isolation_ipc_child PRIVATE -fno-sanitize=address,undefined,thread)
endif()
workers_set_target_output(workers_isolation_ipc_child tests)
add_executable(workers_isolation_ipc_contract isolation_ipc_contract.cpp)
target_link_libraries(workers_isolation_ipc_contract PRIVATE Workers::Workers ${CMAKE_DL_LIBS})
target_compile_definitions(workers_isolation_ipc_contract PRIVATE IPC_PROBE_PATH="$<TARGET_FILE:workers_isolation_ipc_child>")
add_dependencies(workers_isolation_ipc_contract workers_isolation_ipc_child)
workers_set_target_output(workers_isolation_ipc_contract tests)
foreach(mode negative basic private private-cgroup concurrent timeout)
  add_test(NAME workers_isolation_ipc_${mode} COMMAND workers_isolation_ipc_contract ${mode})
  set_tests_properties(workers_isolation_ipc_${mode} PROPERTIES TIMEOUT 20 LABELS "security;ipc;u17a")
endforeach()
set_tests_properties(workers_isolation_ipc_private PROPERTIES LABELS "security;ipc;u17a;private-root;kernel-enforcement")
set_tests_properties(workers_isolation_ipc_private-cgroup PROPERTIES LABELS "security;ipc;u17a;private-root;kernel-enforcement;cgroup-v2")

# GCC-only measurement fixture: no wrappers or gcov calls in installed targets.
if(WORKERS_ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(workers_process_child_coverage_contract child_coverage_contract.cpp)
  target_link_libraries(workers_process_child_coverage_contract PRIVATE Workers::process)
  target_link_options(workers_process_child_coverage_contract PRIVATE "LINKER:--wrap=_exit" "LINKER:--wrap=execve" "LINKER:--wrap=read" "LINKER:--wrap=fcntl" "LINKER:--wrap=pthread_sigmask")
  workers_set_target_output(workers_process_child_coverage_contract tests)
  add_test(NAME workers_process_child_coverage_contract COMMAND $<TARGET_FILE:workers_process_child_coverage_contract>)
  set_tests_properties(workers_process_child_coverage_contract PROPERTIES TIMEOUT 20 LABELS "coverage;process")
endif()

# Independent white-box instance of the real launcher, with normal-exit gcov.
if(WORKERS_ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(workers_isolation_launcher_cleanup_coverage isolation_launcher_cleanup_coverage.cpp)
  target_compile_features(workers_isolation_launcher_cleanup_coverage PRIVATE cxx_std_20)
  target_include_directories(workers_isolation_launcher_cleanup_coverage PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_BINARY_DIR}/generated")
  target_compile_definitions(workers_isolation_launcher_cleanup_coverage PRIVATE WORKERS_GCOV_CHILD_FLUSH=1)
  target_link_libraries(workers_isolation_launcher_cleanup_coverage PRIVATE SyError::SyError)
  workers_set_target_output(workers_isolation_launcher_cleanup_coverage tests)
  add_test(NAME workers_isolation_launcher_cleanup_coverage COMMAND $<TARGET_FILE:workers_isolation_launcher_cleanup_coverage>)
  set_tests_properties(workers_isolation_launcher_cleanup_coverage PROPERTIES TIMEOUT 20 LABELS "coverage;process")
endif()
