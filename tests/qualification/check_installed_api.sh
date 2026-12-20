#!/usr/bin/env bash
# Independent installed-package contract. No Catch2 or kernel delegation needed.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
jobs="${WORKERS_BUILD_JOBS:-2}"
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo 'WORKERS_BUILD_JOBS must be positive' >&2; exit 2; }
report_root="$root/build/installed-api-reports"
mkdir -p "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
status=0
check_prefix() (
  set -e
  local prefix="$1" process="$2" tls="$3" dest="$4"
  local extra=()
  if [[ ${5:-} == git ]]; then
    extra=(-DWORKERS_SOURCE_ROOT="$root" -DWORKERS_CONSUMER_JOBS="$jobs")
  fi
  cmake -S "$root/tests/compat/installed_api" -B "$dest" \
    -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$prefix" \
    -DEXPECT_PROCESS="$process" -DEXPECT_TLS="$tls" "${extra[@]}"
  cmake --build "$dest" --parallel "$jobs"
  ctest --test-dir "$dest" --no-tests=error --output-on-failure
)
# The argument must name the exact installed Workers CMake package directory.
# Full mode creates independent fresh install prefixes, so disabled features
# cannot accidentally inherit stale headers or libraries from enabled builds.
run_mode() (
  set -e
  local mode="$1" process="$2" tls="$3"
  local prefix="$run/$mode/install"
  cmake -S "$root" -B "$run/$mode/production" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME="$process" -DWORKERS_ENABLE_TLS="$tls" \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$prefix"
  cmake --build "$run/$mode/production" --parallel "$jobs"
  cmake --install "$run/$mode/production"
  local git_check=""
  if [[ "$mode" == combined ]]; then git_check=git; fi
  check_prefix "$prefix/lib/cmake/Workers" "$process" "$tls" "$run/$mode/consumer" "$git_check"
)
record() {
  local mode="$1" rc="$2"
  if (( rc == 0 )); then printf 'PASS %s (exit: 0)\n' "$mode"; else printf 'FAIL %s (exit: %d)\n' "$mode" "$rc"; fi | tee -a "$summary"
  printf '  Log: %s/%s.log\n' "$run" "$mode" >> "$summary"
  grep -E 'Installed header inventory:|Contract mismatch:|ABI contract:|tests passed,|[[:digit:]]+ - .*\(Failed\)' "$run/$mode.log" >> "$summary" || true
  if (( rc != 0 )); then
    status=1
    # Include build/configure errors as well as CTest failures, without reruns.
    if ! grep -q 'tests passed,' "$run/$mode.log"; then
      tail -n 25 "$run/$mode.log" >> "$summary"
    fi
  fi
}
printf 'Workers installed API contract\nRun: %s\n' "$run" > "$summary"
if [[ $# == 4 && "$1" == --installed && "$3" =~ ^(ON|OFF)$ && "$4" =~ ^(ON|OFF)$ ]]; then
  package="$(cd -- "$2" && pwd)"
  [[ -f "$package/WorkersConfig.cmake" ]] || { echo 'Missing WorkersConfig.cmake' >&2; exit 2; }
  set +e
  check_prefix "$package" "$3" "$4" "$run/consumer" > "$run/installed.log" 2>&1
  rc=$?
  set -e
  record installed "$rc"
elif [[ $# == 0 ]]; then
  for entry in 'core OFF OFF' 'process ON OFF' 'tls OFF ON' 'combined ON ON'; do
    read -r mode process tls <<< "$entry"
    printf 'Checking %s (log: %s/%s.log)\n' "$mode" "$run" "$mode"
    set +e
    run_mode "$mode" "$process" "$tls" > "$run/$mode.log" 2>&1
    rc=$?
    set -e
    record "$mode" "$rc"
  done
else
  echo "Usage: $0 [--installed /path/to/Workers/cmake/package ON|OFF ON|OFF]" >&2
  exit 2
fi
if (( status == 0 )); then echo 'Overall: PASSED' | tee -a "$summary"; else echo 'Overall: FAILED' | tee -a "$summary"; fi
cp "$summary" "$report_root/latest-summary.txt"
exit "$status"
