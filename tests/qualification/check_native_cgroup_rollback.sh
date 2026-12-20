#!/usr/bin/env bash
# Slice 05b3: fresh installed Release rollback contracts; real delegated kernel.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=${1:-host}; jobs=${WORKERS_BUILD_JOBS:-4}
[[ $# -le 1 && ( $mode == host || $mode == --local-readonly ) && $jobs =~ ^[1-9][0-9]*$ ]] || { echo 'Usage: check_native_cgroup_rollback.sh [--local-readonly]' >&2; exit 2; }
reports="$root/build/native-cgroup-rollback-reports"; mkdir -p "$reports"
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
printf 'Workers v1.0.0 Slice 05b3 installed rollback acceptance\nRun: %s\nUTC: %s\nMode: %s\nBuild mode: clean\nBuild log: %s/build.log\n' "$run" "$(date -u +%FT%TZ)" "$mode" "$run" > "$summary"
if [[ -n ${LD_PRELOAD:-} || -n ${LD_AUDIT:-} ]]; then
  printf 'BLOCKED: unexpected loader override\n' >> "$summary"; phase=environment; exit 9
fi
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/tests/release/native_cgroup_rollback" -B "$run/consumer" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers"
  cmake --build "$run/consumer" --parallel "$jobs"
} > "$run/build.log" 2>&1
printf 'Build and installed consumer: PASS\n' >> "$summary"
phase=preflight; app="$run/consumer/native_cgroup_rollback_contract"
# Independent ELF checks: consumer exports the test-only interposers and uses
# the freshly installed shared Workers library. No production fault flags.
ldd "$app" > "$run/ldd.log" 2>&1
cat "$run/ldd.log" >> "$summary"
if ! grep -Fq "libWorkers.so.1 => $run/install/lib/libWorkers.so.1 " "$run/ldd.log"; then exit 9; fi
nm -D --defined-only "$app" > "$run/consumer-symbols.log"
nm -D --undefined-only "$run/install/lib/libWorkers.so.1" > "$run/production-symbols.log"
for symbol in openat write unlinkat; do
  if ! grep -Eq " [TW] ${symbol}$" "$run/consumer-symbols.log" || ! grep -Eq " U ${symbol}(@|$)" "$run/production-symbols.log"; then
    printf 'BLOCKED: fault routing symbol absent: %s\n' "$symbol" >> "$summary"; exit 9
  fi
done
printf 'PASS: fresh installed library and exact fault routing symbols\n' >> "$summary"
fixture=$(mktemp -d "$run/injector-XXXXXXXX")
rc=0; timeout 20s "$app" --injector-self-test "$fixture" > "$run/injector.log" 2>&1 || rc=$?
cat "$run/injector.log" >> "$summary"
if ((rc!=0)) || ! grep -Fxq 'PASS injector self-test: pin=1 dual=2 enable=1 migrate=1 restore=1 remove=1 passthrough=1 (not kernel evidence)' "$run/injector.log"; then exit 9; fi
grep -Fxq 'PASS injector two-shot pin and passthrough (not kernel evidence)' "$run/injector.log" || exit 9
phase=contract; rc=0
unset WORKERS_TEST_DELEGATED_CGROUP_ROOT WORKERS_QUALIFICATION_AUTO_FIXTURES
if [[ $mode == --local-readonly ]]; then
  timeout 20s "$app" --local-readonly > "$run/contract.log" 2>&1 || rc=$?
  cat "$run/contract.log" >> "$summary"
  if ((rc==0)) && grep -q '^PASS readonly refusal:' "$run/contract.log"; then
    printf 'BLOCKED: writable normal-user delegation required for real rollback contracts\n' >> "$summary"
    phase=environment; exit 9
  fi
  phase=unexpected; exit 9
fi
timeout 90s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$app" > "$run/contract.log" 2>&1 || rc=$?
cat "$run/contract.log" >> "$summary"
for case in baseline migrate-write enable-write enable-readback close-disable close-restore close-remove dual-failure pin-runner pin-retry pin-identity-change; do
  if ! grep -Fxq "CONTROL PASS $case: singleton=1 owned_writable=1 domain=1 controllers=present" "$run/contract.log"; then phase=environment; exit 9; fi
done
if grep -q '^FAIL unexpected:' "$run/contract.log" || ! grep -Fxq 'PASS parent delegation and fixture cleanup' "$run/contract.log" || ! grep -Fxq 'PASS baseline: restored=1 reacquired=1' "$run/contract.log"; then phase=unexpected; exit 9; fi
for case in migrate-write enable-write enable-readback; do
  grep -Fxq "PASS $case: injected=1 original_errno=EIO restored=1 reacquired=1" "$run/contract.log" || { phase=unexpected; exit 9; }
done
for case in close-disable close-restore close-remove; do
  grep -Fxq "PASS $case: injected=1 cleanup_errno=EIO reserved=1 restored=1 reacquired=1" "$run/contract.log" || { phase=unexpected; exit 9; }
done
grep -Fxq 'PASS dual-failure: injected=2 original_errno=EIO cleanup_errno=EACCES reserved=1 restored=1 reacquired=1' "$run/contract.log" || { phase=unexpected; exit 9; }
if ((rc==0)) && grep -Fxq 'PASS pin-runner: injected=1 original_errno=EMFILE restored=1 reacquired=1' "$run/contract.log" &&
    grep -Fxq 'PASS pin-retry: injected=2 original_errno=EMFILE cleanup_errno=EMFILE reserved=1 restored=1 reacquired=1' "$run/contract.log" &&
    grep -Fxq 'PASS pin-identity-change: injected=2 denied=ESTALE reserved=1 replacement_unchanged=1' "$run/contract.log" &&
    grep -Fxq 'PASS replacement fixture preserved through destructor and reclaimed after process exit' "$run/contract.log" &&
    ! grep -q '^FAIL ' "$run/contract.log"; then
  printf 'GREEN: 11/11 rollback contracts passed (9 original + 2 identity/retry controls)\n' >> "$summary"; phase=complete; exit 0
fi
phase=unexpected; exit 9
