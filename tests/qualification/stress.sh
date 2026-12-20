#!/usr/bin/env bash
# Bounded, repeatable queue/threadpool soak tests (not part of normal CTest).
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$root/tests/qualification/qualification_path.sh"
if [[ -z ${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-} ]]; then
  export WORKERS_QUALIFICATION_AUTO_FIXTURES=1
  exec "$root/tests/qualification/run_with_delegated_cgroup.sh" "$root/tests/qualification/stress.sh" "$@"
fi
cd "$root"
clean=0
reuse=0
if [[ "${1:-}" == "--reuse" ]]; then reuse=1; shift; fi
if [[ "${1:-}" == "--clean" ]]; then clean=1; shift; fi
iterations="${1:-10}"
if (( $# > 1 )) || ! [[ "$iterations" =~ ^[1-9][0-9]*$ ]] || (( iterations > 1000 )); then
  echo 'Usage: tests/qualification/stress.sh [--clean|--reuse] [iterations: 1..1000]' >&2; exit 2
fi
source "$root/tests/qualification/qualification_fixture_checks.sh"
workers_require_qualification_fixtures
build="$root/build/stress"
if (( clean )); then rm -rf -- "$build"; fi
if (( ! reuse )); then
catch_args=()
if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE"); fi
debug_args=()
if [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]]; then debug_args=(-DCMAKE_CXX_FLAGS_DEBUG=-g1); fi
cmake -S "$root" -B "$build" "${catch_args[@]}" "${debug_args[@]}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DWORKERS_BUILD_TESTS=ON \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON -DWORKERS_BUILD_PROCESS_TESTS=ON -DWORKERS_ENABLE_MQTT=ON -DWORKERS_BUILD_EXECUTION_TESTS=ON \
  -DWORKERS_BUILD_STRESS=ON -DWORKERS_ENABLE_STRESS_TESTS=ON \
  -DWORKERS_ENABLE_COVERAGE=OFF
cmake --build "$build" --parallel "${WORKERS_BUILD_JOBS:-2}"
else
  [[ -f "$build/CMakeCache.txt" ]] || { echo 'Missing smoke build' >&2; exit 2; }
fi
# Test the normal regression suite once, then repeat the deliberately isolated soak suite.
if (( ! reuse )); then
  "$root/tests/qualification/run_qualification_ctest.sh" "$build/ctest-stress-regression.log" --no-tests=error --test-dir "$build" -E '^(workers_stress|workers_process_lifecycle_stress)$' --output-on-failure
fi
ctest --no-tests=error --test-dir "$build" -R '^workers_stress$' --repeat "until-fail:${iterations}" --output-on-failure
ctest --no-tests=error --test-dir "$build" -R '^workers_process_lifecycle_stress$' --repeat "until-fail:${iterations}" --output-on-failure
