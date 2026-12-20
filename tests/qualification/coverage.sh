#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$root/tests/qualification/qualification_path.sh"
cd "$root"
for tool in gcov cmake ctest awk; do
  command -v "$tool" >/dev/null || { echo "Coverage tool missing: $tool" >&2; exit 2; }
done
if (( $# > 1 )) || { (( $# == 1 )) && [[ "$1" != "--clean" ]]; }; then
  echo "Usage: tests/qualification/coverage.sh [--clean]" >&2; exit 2
fi
jobs="${WORKERS_BUILD_JOBS:-32}"
if ! [[ "$jobs" =~ ^[1-9][0-9]?$ ]] || (( jobs > 64 )); then
  echo 'WORKERS_BUILD_JOBS must be 1..64' >&2; exit 2
fi
export WORKERS_BUILD_JOBS="$jobs"
# Linux cgroup v2 POSITIVE contract tests are mandatory in this coverage
# preset. A regular terminal's cgroup is usually not delegated, so enter an
# isolated delegated *test* scope automatically. The preflight is read-only.
# Neither an invalid explicit delegation nor a failed bootstrap may silently
# fall back to running the tests without kernel enforcement.
workers_cgroup_runner_ready() {
  local membership="" hierarchy controllers path
  [[ "$(stat -f -c %T /sys/fs/cgroup 2>/dev/null)" == cgroup2fs ]] || return 1
  while IFS=: read -r hierarchy controllers path; do
    if [[ "$hierarchy" == 0 && -z "$controllers" ]]; then
      membership="$path"
      break
    fi
  done < /proc/self/cgroup
  [[ "$membership" == /* && "$membership" != *..* && "$membership" != *\\* ]] || return 1

  local mount_root=/sys/fs/cgroup member selected available enabled members owner
  member="$(readlink -e -- "$mount_root$membership" 2>/dev/null)" || return 1
  if [[ -n "${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-}" ]]; then
    selected="$(readlink -e -- "$WORKERS_TEST_DELEGATED_CGROUP_ROOT" 2>/dev/null)" || return 1
    # Mirror the production isolation boundary: owned descendants of the
    # runner or its immediate delegated parent only.
    if [[ "$selected" != "$member" && "$selected" != "$member/"* &&
          !( "$selected" == "${member%/*}" && "$selected" != "$mount_root" ) ]]; then
      return 1
    fi
  else
    selected="$member"
  fi
  [[ "$selected" == "$mount_root/"* ]] || return 1
  owner="$(stat -c %u -- "$selected" 2>/dev/null)" || return 1
  [[ "$owner" == "$EUID" && -w "$selected" && -x "$selected" &&
     -r "$selected/cgroup.controllers" && -r "$selected/cgroup.subtree_control" &&
     -r "$selected/cgroup.procs" && -w "$selected/cgroup.subtree_control" &&
     -w "$selected/cgroup.procs" ]] || return 1
  available="$(<"$selected/cgroup.controllers")"
  enabled="$(<"$selected/cgroup.subtree_control")"
  members="$(<"$selected/cgroup.procs")"
  [[ " $available " == *' memory '* && " $available " == *' pids '* &&
     " $enabled " == *' memory '* && " $enabled " == *' pids '* &&
     -z "$members" ]]
}

if [[ "$(uname -s)" == Linux ]] && ! workers_cgroup_runner_ready; then
  if [[ -n "${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-}" ]]; then
    echo 'Coverage: explicit delegated cgroup root is not usable; refusing to bypass enforcement.' >&2
    exit 2
  fi
  if [[ "${WORKERS_COVERAGE_AUTOSCOPE_ENTERED:-}" == 1 ]]; then
    echo 'Coverage: auto-created delegated scope is not usable; refusing recursive scope creation.' >&2
    exit 2
  fi
  echo 'Coverage: cgroup v2 delegation is not ready; entering a delegated user scope.' >&2
  export WORKERS_QUALIFICATION_AUTO_FIXTURES=1
  exec "$root/tests/qualification/run_with_delegated_cgroup.sh" \
    env WORKERS_COVERAGE_AUTOSCOPE_ENTERED=1 "$root/tests/qualification/coverage.sh" "$@"
fi

source "$root/tests/qualification/qualification_fixture_checks.sh"
workers_require_qualification_fixtures
build="$root/build/coverage"
report="$root/coverage-report"
if [[ "${1:-}" == "--clean" ]]; then
  rm -rf -- "$build" "$report"
fi
catch_args=()
if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE"); fi
debug_args=()
if [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]]; then debug_args=(-DCMAKE_CXX_FLAGS_DEBUG=-g1); fi
cmake --preset coverage "${catch_args[@]}" "${debug_args[@]}" -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_BUILD_PROCESS_TESTS=ON -DWORKERS_ENABLE_MQTT=ON -DWORKERS_BUILD_EXECUTION_TESTS=ON
cmake --build --preset coverage --parallel "$jobs"
# cppdeps v1.0 recreates its fixture repository but retains checkout and lock
# state in this private binary-directory scratch tree. Reset only that tree.
rm -rf -- "$build/_deps/cppdeps-build/tmp"
# Prevent previous runs from contaminating execution counts.
find "$build" -name '*.gcda' -type f -delete
# On failure, CTest already prints diagnostics before its summary. Repeat
# only the failed cases at the *end* of the log, so tail-based deployment
# automation also captures the assertion/compiler error without rerunning tests.
ctest_status=0
if "$root/tests/qualification/run_qualification_ctest.sh" "$build/ctest-coverage.log" --no-tests=error --test-dir "$build" --output-on-failure -j 1; then
  :
else
  ctest_status=$?
  echo "Coverage: CTest failed ($ctest_status); collecting diagnostic coverage only." >&2
  bash "$root/tests/qualification/print_ctest_failures.sh" "$build" >&2 || true
fi
mkdir -p "$report/gcov"
report_status=0
"$root/tests/qualification/gcov_report.sh" "$root" "$build" "$report/gcov" "$report/COVERAGE.md" "$report/uncovered-lines.tsv" "$report/gcov-summary.txt" || report_status=$?
# An absent .gcda is safe only when gcov itself reports NO executable lines.
# This independent fail-closed gate does not alter the 100% line coverage calculation.
audit_status=0
"$root/tests/qualification/audit_missing_gcda.sh" "$root" "$build" || audit_status=$?
if (( ctest_status != 0 )); then
  echo "Coverage gate FAILED: CTest status $ctest_status (coverage report is diagnostic only)." >&2
  exit "$ctest_status"
fi
(( report_status == 0 )) || exit "$report_status"
exit "$audit_status"
