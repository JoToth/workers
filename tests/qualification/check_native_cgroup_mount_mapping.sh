#!/usr/bin/env bash
# 05b2 installed Release mount mapping gate. Delegation adapter is test-only.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=${1:-host}; jobs=${WORKERS_BUILD_JOBS:-4}
[[ $# -le 1 && ( $mode == host || $mode == --local-readonly ) && $jobs =~ ^[1-9][0-9]*$ ]] || { echo 'Usage: check_native_cgroup_mount_mapping.sh [--local-readonly]' >&2; exit 2; }
reports="$root/build/native-cgroup-mount-mapping-reports"; mkdir -p "$reports"
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"; phase=build
finish() {
  local rc=$? verdict=FAILED tmp
  trap - EXIT
  if ((rc==0)) && [[ $phase == complete ]]; then verdict=PASSED; elif ((rc==0)); then rc=9; fi
  if [[ $phase == build && -f $run/build.log ]]; then tail -n 60 "$run/build.log" >> "$summary"; fi
  printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp=$(mktemp "$reports/.latest-XXXXXXXX"); cp "$summary" "$tmp"; mv -f "$tmp" "$reports/latest-summary.txt"; cat "$summary"; exit "$rc"
}
trap finish EXIT; trap 'exit 130' INT; trap 'exit 143' TERM
printf 'Workers v1.0.0 Slice 05b2 installed effective mount mapping acceptance\nRun: %s\nUTC: %s\nMode: %s\nBuild log: %s/build.log\n' "$run" "$(date -u +%FT%TZ)" "$mode" "$run" > "$summary"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/tests/release/native_cgroup_mount_mapping" -B "$run/consumer" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers"
  cmake --build "$run/consumer" --parallel "$jobs"
} > "$run/build.log" 2>&1
printf 'Build and installed consumer: PASS\n' >> "$summary"
phase=contract; app="$run/consumer/native_cgroup_mount_mapping_contract"; rc=0
unset WORKERS_TEST_DELEGATED_CGROUP_ROOT
alias=$(mktemp -d /tmp/workers-05b2-view-XXXXXXXX)
# The mount exists only in the probe's private namespace, never in this shell.
if [[ $mode == --local-readonly ]]; then
  timeout 45s "$app" --local-readonly "$alias" > "$run/contract.log" 2>&1 || rc=$?
else
  timeout 90s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$app" host "$alias" > "$run/contract.log" 2>&1 || rc=$?
fi
cat "$run/contract.log" >> "$summary"
rmdir -- "$alias" || { phase=unexpected; exit 9; }
if [[ $mode == --local-readonly ]]; then
  if ((rc==0 || rc==8)) && grep -q '^PASS readonly-mount-control:' "$run/contract.log"; then
    printf 'BLOCKED: writable normal-user delegation required for real positive mapping contracts\n' >> "$summary"
    phase=environment; exit 9
  fi
  phase=environment; exit 9
fi
for case in conventional rooted alternate; do
  if ! grep -Fxq "CONTROL PASS $case: same_inode=1 singleton=1 writable=1 kernel_roundtrip=1 mountinfo=1" "$run/contract.log"; then phase=environment; exit 9; fi
done
if grep -q '^FAIL unexpected' "$run/contract.log" || ! grep -Fxq 'PASS conventional: visible=1 isolation=1 bootstrap=1 restored=1' "$run/contract.log" || ! grep -Fxq 'PASS parent mount namespace and fixture cleanup' "$run/contract.log"; then phase=unexpected; exit 9; fi
if ((rc==8)) && grep -Fxq 'FAIL rooted: valid mount mapping rejected; native=ENOTSUP isolation=denied visible=1 unchanged=1' "$run/contract.log" && grep -Fxq 'FAIL alternate: valid mount mapping rejected; native=ENOTSUP isolation=denied visible=0 unchanged=1' "$run/contract.log"; then exit 8; fi
if ((rc==0)) && grep -Fxq 'PASS rooted: visible=1 isolation=1 bootstrap=1 restored=1' "$run/contract.log" && grep -Fxq 'PASS alternate: visible=1 isolation=1 bootstrap=1 restored=1' "$run/contract.log"; then phase=complete; exit 0; fi
phase=unexpected; exit 9
