#!/usr/bin/env bash
# Release validation: GCC/Clang AddressSanitizer + UndefinedBehaviorSanitizer.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$root/tests/qualification/qualification_path.sh"
if [[ -z ${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-} ]]; then
  export WORKERS_QUALIFICATION_AUTO_FIXTURES=1
  exec "$root/tests/qualification/run_with_delegated_cgroup.sh" "$root/tests/qualification/sanitize.sh" "$@"
fi
cd "$root"
clean=0
if [[ "${1:-}" == "--clean" ]]; then clean=1; shift; fi
if (( $# != 0 )); then echo 'Usage: tests/qualification/sanitize.sh [--clean]' >&2; exit 2; fi
for tool in cmake ctest; do command -v "$tool" >/dev/null || { echo "Missing: $tool" >&2; exit 2; }; done
source "$root/tests/qualification/qualification_fixture_checks.sh"
workers_require_qualification_fixtures
build="$root/build/sanitize"
if (( clean )); then rm -rf -- "$build"; fi
# Instrument both compilation and final linking; do not mix gcov flags into this build.
catch_args=()
if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE"); fi
debug_args=()
if [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]]; then debug_args=(-DCMAKE_CXX_FLAGS_DEBUG=-g1); fi
cmake -S "$root" -B "$build" "${catch_args[@]}" "${debug_args[@]}" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DWORKERS_BUILD_TESTS=ON \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON -DWORKERS_BUILD_PROCESS_TESTS=ON -DWORKERS_ENABLE_MQTT=ON -DWORKERS_BUILD_EXECUTION_TESTS=ON \
  -DWORKERS_ENABLE_COVERAGE=OFF \
  -DWORKERS_BUILD_STRESS=OFF \
  '-DCMAKE_CXX_FLAGS=-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined' \
  '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined' \
  '-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address,undefined'
cmake --build "$build" --parallel "${WORKERS_BUILD_JOBS:-2}"
# Avoid assuming sanitizer success: any failing CTest yields nonzero status.
# Explicit defaults, still overridable by the calling environment.
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
"$root/tests/qualification/run_qualification_ctest.sh" "$build/ctest-asan-ubsan.log" --phase asan --no-tests=error --test-dir "$build" --output-on-failure
