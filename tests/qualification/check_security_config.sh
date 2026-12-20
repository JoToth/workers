#!/usr/bin/env bash
# Fresh installed-package configuration boundary contract; no Catch2 or delegation.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=release
build_type=Release
flags=()
if [[ ${1:-} == --tsan ]]; then
  mode=tsan; build_type=Debug; shift
  flags=('-DCMAKE_CXX_FLAGS=-O1 -g -fno-omit-frame-pointer -fsanitize=thread'
         '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread' '-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread')
  # This focused gate must not inherit diagnostic suppressions or disabled checks.
  export TSAN_OPTIONS=halt_on_error=1:history_size=7:detect_deadlocks=1
fi
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_security_config.sh [--tsan]' >&2; exit 2; }
jobs="${WORKERS_BUILD_JOBS:-2}"
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo 'WORKERS_BUILD_JOBS must be positive' >&2; exit 2; }
report_root="$root/build/security-config-reports"
if [[ $mode == tsan ]]; then report_root="$root/build/security-config-tsan-reports"; fi
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
phase=build
finish() {
  local rc=$? tmp verdict=FAILED
  trap - EXIT
  if (( rc == 0 )) && [[ "$phase" == complete ]]; then verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  if [[ -f "$run/contract.log" ]]; then
    grep -E '^(PASS |FAIL |SUMMARY:|[0-9]+% tests passed)' "$run/contract.log" >> "$summary" || true
    if ! grep -q '^SUMMARY:' "$run/contract.log"; then tail -n 40 "$run/contract.log" >> "$summary"; fi
  elif [[ -f "$run/build.log" ]]; then
    tail -n 40 "$run/build.log" >> "$summary"
  fi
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
printf 'Workers v1.0.0 security configuration contract (%s)\nRun: %s\nUTC: %s\nBuild log: %s/build.log\nContract log: %s/contract.log\n' "$mode" "$run" "$(date -u +%FT%TZ)" "$run" "$run" > "$summary"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE="$build_type" "${flags[@]}" \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/tests/security_config" -B "$run/consumer" -DCMAKE_BUILD_TYPE="$build_type" "${flags[@]}" \
    -DWorkers_DIR="$run/install/lib/cmake/Workers"
  cmake --build "$run/consumer" --parallel "$jobs"
} > "$run/build.log" 2>&1
printf 'Build and installed consumer: PASS\n' >> "$summary"
phase=contract
# Verbose even on success so individual case outcomes are retained in the summary.
ctest --test-dir "$run/consumer" --no-tests=error --verbose > "$run/contract.log" 2>&1 || rc=$?
# CTest -V prefixes each output line with the test number. Normalize only the
# report copy; retain the full original log. No mock or previous run accepted.
sed -E 's/^[0-9]+: //' "$run/contract.log" > "$run/contract-normalized.log"
mv -- "$run/contract.log" "$run/ctest-verbose.log"
mv -- "$run/contract-normalized.log" "$run/contract.log"
if (( ${rc:-0} != 0 )); then exit "$rc"; fi
[[ $(grep -c '^PASS ' "$run/contract.log" || true) == 16 && $(grep -Fxc 'SUMMARY: 16 PASS, 0 FAIL (16 required)' "$run/contract.log" || true) == 1 ]]
phase=complete
