#!/usr/bin/env bash
# Independent, fresh Release install and application acceptance (RED and GREEN).
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_integrated_distributed_application.sh' >&2; exit 2; }
jobs="${WORKERS_BUILD_JOBS:-2}"
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo 'WORKERS_BUILD_JOBS must be positive' >&2; exit 2; }
report_root="$root/build/integrated-distributed-application-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
phase=build
finish() {
  local rc=$? tmp verdict=FAILED
  trap - EXIT
  if (( rc == 0 )) && [[ $phase == complete ]]; then verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  if [[ -f "$run/contract.log" ]]; then
    grep -E 'CONTRACT (PASS|FAIL)|CONTROL FAIL|application exit=|Test #[0-9]+:|tests passed,|tests failed out of' "$run/contract.log" >> "$summary" || true
    if ! grep -q 'tests passed,' "$run/contract.log"; then tail -n 40 "$run/contract.log" >> "$summary"; fi
  elif [[ -f "$run/build.log" ]]; then tail -n 40 "$run/build.log" >> "$summary"; fi
  printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp="$(mktemp "$report_root/.latest-XXXXXXXX")"
  cp -- "$summary" "$tmp"
  mv -f -- "$tmp" "$report_root/latest-summary.txt"
  cat -- "$summary"
  exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers v1.0.0 Slice 04f Integrated Distributed Application acceptance\nRun: %s\nUTC: %s\nBuild log: %s/build.log\nContract log: %s/contract.log\n' "$run" "$(date -u +%FT%TZ)" "$run" "$run" > "$summary"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/examples/applications/integrated_distributed_application" -B "$run/application" \
    -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers"
  cmake --build "$run/application" --parallel "$jobs"
} > "$run/build.log" 2>&1
printf 'Build and installed application: PASS\n' >> "$summary"
phase=contract
ctest --test-dir "$run/application" --no-tests=error --verbose > "$run/contract.log" 2>&1
[[ $(grep -c 'CONTRACT PASS ' "$run/contract.log" || true) == 6 ]]
grep -Fq '100% tests passed, 0 tests failed out of 6' "$run/contract.log"
phase=complete
