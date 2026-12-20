#!/usr/bin/env bash
# Fail-closed Release qualification: production artifacts + installed consumer + optimized CTest.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$root/tests/qualification/qualification_path.sh"
if [[ -z ${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-} ]]; then
  export WORKERS_QUALIFICATION_AUTO_FIXTURES=1
  exec "$root/tests/qualification/run_with_delegated_cgroup.sh" "$root/tests/qualification/release_qualification.sh" "$@"
fi
clean=0
if [[ "${1:-}" == '--clean' ]]; then clean=1; shift; fi
if (( $# != 0 )); then echo 'Usage: tests/qualification/release_qualification.sh [--clean]' >&2; exit 2; fi
for tool in cmake ctest c++ readelf; do
  command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 2; }
done
# Fail early instead of rebuilding both production variants before discovering
# that the required MQTT-enabled qualification cannot even be configured.
for tool in pkg-config mosquitto mosquitto_passwd openssl; do
  command -v "$tool" >/dev/null || { echo "Release UNQUALIFIED: missing $tool" >&2; exit 2; }
done
pkg-config --atleast-version=2.0 libmosquitto || { echo 'Release UNQUALIFIED: libmosquitto >= 2.0 development package required' >&2; exit 2; }
source "$root/tests/qualification/qualification_fixture_checks.sh"
workers_require_qualification_fixtures
jobs="${WORKERS_BUILD_JOBS:-2}"
if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then echo 'WORKERS_BUILD_JOBS must be positive' >&2; exit 2; fi
build="$root/build/release-qualification"
install_root="$root/build/release-install"
if (( clean )); then rm -rf -- "$build" "$install_root" "$root/build/release-production-core" "$root/build/release-production-process"; fi
assert_clean_flags() {
  local cache="$1"
  if grep -E '^CMAKE_(CXX_FLAGS|EXE_LINKER_FLAGS|SHARED_LINKER_FLAGS)(:|_)' "$cache" | grep -E -- '-fsanitize|--coverage|-fprofile-arcs|-ftest-coverage' >&2; then
    echo "Release gate: sanitizer/coverage flags detected in $cache" >&2; exit 1
  fi
  grep -q '^CMAKE_BUILD_TYPE:STRING=Release$' "$cache" || { echo 'Not Release build' >&2; exit 1; }
  grep -q '^WORKERS_ENABLE_COVERAGE:BOOL=OFF$' "$cache" || { echo 'Coverage must be OFF' >&2; exit 1; }
}
# Separate clean installs: compare process-enabled vs process-disabled distribution.
for mode in core process; do
  enabled=OFF
  [[ "$mode" == process ]] && enabled=ON
  prod="$root/build/release-production-$mode"
  prefix="$install_root/$mode"
  cmake -S "$root" -B "$prod" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
    -DWORKERS_ENABLE_PROCESS_RUNTIME="$enabled" -DWORKERS_ENABLE_TLS="$enabled" -DWORKERS_ENABLE_MQTT=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DCMAKE_INSTALL_PREFIX="$prefix"
  assert_clean_flags "$prod/CMakeCache.txt"
  cmake --build "$prod" --parallel "$jobs"
  cmake --install "$prod"
  lib="$(find "$prefix" -type f -name 'libWorkers.so*' | head -n 1)"
  [[ -n "$lib" ]] || { echo 'Missing installed libWorkers.so' >&2; exit 1; }
  if readelf -d "$lib" | grep -E 'NEEDED.*(libasan|libubsan|libtsan|libgcov)' >&2; then
    echo 'Production shared library depends on sanitizer/coverage runtime' >&2; exit 1
  fi
  # Test linking *and running* against the installed CMake package, not build-tree headers.
  smoke="$build/consumer-$mode"
  mkdir -p "$smoke"
  cat > "$smoke/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(WorkersReleaseConsumer LANGUAGES CXX)
find_package(Workers CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_compile_features(consumer PRIVATE cxx_std_20)
target_link_libraries(consumer PRIVATE Workers::Workers)
CMAKE
  cat > "$smoke/main.cpp" <<'CPP'
#include <Workers/runtime/supervisor.hpp>
#if WORKERS_ENABLE_TLS
#include <Workers/runtime/tls_authenticated_channel.hpp>
#endif
int main() {
  Workers::runtime::Supervisor supervisor;
#if WORKERS_ENABLE_TLS
  if (Workers::runtime::TlsAuthenticatedChannel::authenticate(
      -1, Workers::runtime::TlsChannelRole::client, {})) return 1;
#endif
  return supervisor.domain_state(supervisor.root()).has_value() ? 0 : 1;
}
CPP
  cmake -S "$smoke" -B "$smoke/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$prefix"
  cmake --build "$smoke/build" --parallel "$jobs"
  "$smoke/build/consumer"
  legacy="$build/legacy-consumer-$mode"
  cmake -S "$root/tests/compat" -B "$legacy" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$prefix"
  cmake --build "$legacy" --parallel "$jobs"
  "$legacy/workers_downstream_smoke"
  printf 'Release package/consumer gate PASSED (%s)\n' "$mode"
  if [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]]; then
    rm -rf -- "$prod" "$smoke" "$legacy"
  fi
done
# Independent Release test build, with real Linux isolation/kernel enforcement enabled.
catch_args=()
if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then catch_args=(-DFETCHCONTENT_SOURCE_DIR_CATCH2="$WORKERS_R03_CATCH2_SOURCE"); fi
cmake -S "$root" -B "$build/tests" "${catch_args[@]}" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON -DWORKERS_ENABLE_MQTT=ON -DWORKERS_BUILD_PROCESS_TESTS=ON \
  -DWORKERS_BUILD_TESTS=ON -DWORKERS_BUILD_STRESS=ON -DWORKERS_ENABLE_STRESS_TESTS=ON \
  -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF \
  -DWORKERS_ENABLE_COVERAGE=OFF
assert_clean_flags "$build/tests/CMakeCache.txt"
cmake --build "$build/tests" --parallel "$jobs"
"$root/tests/qualification/run_qualification_ctest.sh" "$build/ctest-release.log" --no-tests=error --test-dir "$build/tests" --output-on-failure --stop-on-failure
printf '%s\n' 'Release qualification PASSED: production core+process/TLS installs, real consumers, optimized CTest.'
