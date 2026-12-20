#!/usr/bin/env bash
# Independent Release benchmark; correctness checks, not a coverage substitute.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
jobs="${WORKERS_BUILD_JOBS:-2}"
[[ $# == 0 && "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo "Usage: $0 (WORKERS_BUILD_JOBS must be positive)" >&2; exit 2; }
report_root="$root/build/performance-reports"
mkdir -p "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
stage=setup
finish() {
  local rc=$?
  trap - EXIT
  if (( rc == 0 )); then echo 'Overall: PASSED' >> "$summary"; else
    printf 'Overall: FAILED (stage: %s, exit: %d)\n' "$stage" "$rc" >> "$summary"
    [[ ! -f "$run/$stage.log" ]] || tail -n 25 "$run/$stage.log" >> "$summary"
  fi
  cp "$summary" "$report_root/latest-summary.txt"
  cat "$summary"
  exit "$rc"
}
trap finish EXIT
printf 'Workers v1.0.0 performance baseline\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
{
  printf 'Kernel: '; uname -srmo
  printf 'CPU: '; awk -F ': *' '/^model name[[:space:]]*:/ { print $2; exit }' /proc/cpuinfo
  grep '^Cpus_allowed_list:' /proc/self/status
  printf 'Visible logical CPUs: '; getconf _NPROCESSORS_ONLN
  printf 'Build jobs: %s\nBuild type: Release (process + TLS, coverage OFF)\n' "$jobs"
} >> "$summary"
stage=report-contract
{ cmake -S "$root/tests/qualification" -B "$run/report-tool" -DCMAKE_BUILD_TYPE=Release && cmake --build "$run/report-tool" --target workers_benchmark_report --parallel "$jobs" && "$run/report-tool/workers_benchmark_report" --selftest; } > "$run/report-contract.log" 2>&1
printf 'Report contract: PASS (7 tests)\n' >> "$summary"
# Fresh build + exact installed package, never reuse a stale developer install.
stage=build
prefix="$run/install"
echo "Building Release (log: $run/build.log)"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$prefix"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/examples/benchmarks/baseline" -B "$run/consumer" -DCMAKE_BUILD_TYPE=Release \
    -DWorkers_DIR="$prefix/lib/cmake/Workers"
  cmake --build "$run/consumer" --parallel "$jobs"
} > "$run/build.log" 2>&1
{
  grep -E '^CMAKE_CXX_(COMPILER:|FLAGS:|FLAGS_RELEASE:)' "$run/production/CMakeCache.txt"
  grep -E '^CMAKE_CXX_(COMPILER:|FLAGS:|FLAGS_RELEASE:)' "$run/consumer/CMakeCache.txt" | sed 's/^/Consumer /'
  grep -E 'CMAKE_CXX_COMPILER_(ID|VERSION) ' "$run/production"/CMakeFiles/*/CMakeCXXCompiler.cmake
  cmake --version | sed -n '1p'
  printf 'Build: PASS\n'
} >> "$summary"
stage=measure
echo "Measuring (raw: $run/raw.tsv)"
# Timeout is a hang guard only, not a performance threshold.
timeout --kill-after=10s 600s "$run/consumer/workers_baseline" \
  "$run/consumer/workers_baseline_child" "$root/tests/domain/tls_fixtures" \
  > "$run/raw.tsv" 2> "$run/measure.log"
stage=validate
"$run/report-tool/workers_benchmark_report" "$run/raw.tsv" "$run" \
  > "$run/metrics.txt" 2> "$run/validate.log"
cat "$run/metrics.txt" >> "$summary"
printf 'Raw samples: %s/raw.tsv\nPer-batch statistics: %s/batches.tsv\n' "$run" "$run" >> "$summary"

rm -rf -- "$run/production" "$run/consumer" "$run/install" "$run/report-tool"
