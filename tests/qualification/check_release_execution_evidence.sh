#!/usr/bin/env bash
# Validate the just-completed full CTest log. Do not rerun tests to get evidence.
set -euo pipefail
export LC_ALL=C
[[ $# -ge 1 && $# -le 2 && -s $1 ]] || { echo 'Usage: check_release_execution_evidence.sh CTEST_LOG [full|asan|tsan-kernel|tsan-runtime]' >&2; exit 2; }
log=$1
if ! grep -Eq '^100% tests passed, 0 tests failed out of [1-9][0-9]*$' "$log" || grep -Eq '\*\*\*(Skipped|Not Run|Failed|Timeout|Exception)|The following tests did not run' "$log"; then
  echo 'FAIL: missing successful CTest summary or skipped/failed tests' >&2; exit 1
fi
# CTest reports skipped cases as successful in its percentage. Require a
# single summary and a matching count of actual passing test records.
summary_count=$(sed -nE 's/^100% tests passed, 0 tests failed out of ([1-9][0-9]*)$/\1/p' "$log")
passed_count=$(grep -Ec '^[[:space:]]*[0-9]+/[0-9]+ Test +#[0-9]+: +[^ ]+ +[.]+ +Passed +[0-9.]+ sec$' "$log" || true)
if [[ ! $summary_count =~ ^[1-9][0-9]*$ || $passed_count != "$summary_count" ]]; then
  echo 'FAIL: CTest summary and passing record count differ' >&2; exit 1
fi
phase=${2:-full}
# Explicit phase requirements, independent of the actual test output.
body=(workers_process_body workers_process_group_body workers_body_cgroup_rejection
      workers_body_cgroup_kernel workers_cgroup_managed_kernel
      workers_execution_process_body_affinity workers_cpuset_domain_body_kernel)
interposition=(workers_process_group_body_failure workers_cgroup_managed_failure_kernel
               workers_execution_host_startup_failure workers_public_api_failure)
namespace=(workers_namespace_seccomp_enforcement_contract_tests workers_private_root_mount_contract_tests workers_isolation_ipc_private workers_isolation_ipc_private-cgroup)
runtime=(workers_isolation_ipc_negative workers_isolation_ipc_basic workers_isolation_ipc_concurrent workers_isolation_ipc_timeout workers_cgroup_v2_enforcement_contract_tests workers_process_body_guard
         workers_execution_native_affinity workers_executable_affinity workers_cpuset_domain_kernel
         workers_cpuset_threaded_kernel workers_cgroup_threaded_kernel
         workers_mqtt_options workers_managed_mqtt_plain workers_managed_mqtt_tls
         workers_managed_mqtt_bad-host workers_managed_mqtt_bad-auth workers_managed_mqtt_cgroup)
case "$phase" in
  full) required=("${namespace[@]}" "${body[@]}" "${interposition[@]}" "${runtime[@]}");;
  asan) required=("${namespace[@]}" "${body[@]}" "${runtime[@]}");;
  tsan-kernel) required=("${namespace[@]}" "${body[@]}" "${interposition[@]}" workers_cgroup_v2_enforcement_contract_tests);;
  tsan-runtime) required=("${runtime[@]}");;
  *) echo "FAIL: unknown evidence phase: $phase" >&2; exit 2;;
esac
# The kernel phase is an exact selection; the instrumented phase may have
# additional concurrency contracts, but never the unsanitized-only cases.
if [[ $phase == tsan-kernel && $summary_count != "${#required[@]}" ]]; then
  echo 'FAIL: wrong unsanitized test inventory size' >&2; exit 1
fi
if [[ $phase == tsan-runtime || $phase == asan ]]; then
  forbidden=("${interposition[@]}")
  if [[ $phase == tsan-runtime ]]; then forbidden+=("${namespace[@]}" "${body[@]}"); fi
  for test in "${forbidden[@]}"; do
    if grep -Eq "Test +#[0-9]+: +${test} +[.]+ +Passed" "$log"; then
      echo "FAIL: unexpected test in $phase: $test" >&2; exit 1
    fi
  done
fi
for test in "${required[@]}"; do
  if [[ $(grep -Ec "Test +#[0-9]+: +${test} +[.]+ +Passed +[0-9.]+ sec" "$log" || true) != 1 ]]; then
    echo "FAIL: missing or duplicate passing evidence for $test" >&2; exit 1
  fi
done
echo "PASS: required $phase execution tests passed; no skips"
