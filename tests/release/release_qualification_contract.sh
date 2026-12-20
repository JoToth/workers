#!/usr/bin/env bash
# Current package qualification with historical v0.5.0 documentation preserved.
# No intentional FAIL macros or production modifications. External CMake projects
# are isolated in the CTest binary directory; a failing requirement is genuine RED.
set -uo pipefail
root="${1:?source root required}"
work="${2:?scratch directory required}"
rm -rf -- "$work"
mkdir -p "$work"
red=0
pass=0
check() {
  local title="$1"
  shift
  if "$@"; then
    printf '  PASS %s\n' "$title"
    pass=$((pass + 1))
  else
    local status=$?
    printf '  FAIL %s (exit status %d)\n' "$title" "$status"
    printf '    Failed check:'
    printf ' %q' "$@"
    printf '\n'
    # quiet() captures compiler/CMake diagnostics. A missing diagnostic here
    # previously made unrelated release qualification failures opaque in CTest.
    if [[ "${1:-}" == quiet && -f "$work/last-command.log" ]]; then
      printf '    Last command output (up to 120 trailing lines):\n'
      tail -n 120 -- "$work/last-command.log"
    fi
    red=$((red + 1))
  fi
}
quiet() { "$@" >"$work/last-command.log" 2>&1; }
contains() { grep -qE "$2" "$1"; }
not_exists() { [[ ! -e "$1" ]]; }
exists() { [[ -f "$1" ]]; }

printf '=== REL-01/02 v1.0.0 release candidate qualification contracts ===\n'
check 'REL-01 project advertises v1.0.0 candidate' \
  contains "$root/CMakeLists.txt" '^project\(Workers VERSION 1\.0\.0 LANGUAGES CXX\)'

check 'REL-01 VERSION is exactly 1.0.0' \
  bash -c '[[ $(cat "$1") == 1.0.0 ]]' _ "$root/VERSION"
for report in 'run_performance_baseline.sh:performance baseline' 'check_deployment.sh:deployment acceptance' 'check_operational_acceptance.sh:integrated operational acceptance'; do
  script="${report%%:*}"
  label="${report#*:}"
  check "REL-01 $label report identity" \
    grep -Fq "Workers v1.0.0 $label" "$root/tests/qualification/$script"
done

# Clean independent package installations; never depend on the current build tree.
for variant in core process; do
  enabled=OFF
  if [[ "$variant" == process ]]; then enabled=ON; fi
  if ! quiet cmake -S "$root" -B "$work/$variant-build" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME="$enabled" \
      -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF \
      -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_FETCH_CATCH2=OFF \
      -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
      -DCMAKE_INSTALL_DATADIR=share -DCMAKE_INSTALL_PREFIX="$work/$variant-install"; then
    printf 'SETUP ERROR: CMake configure (%s)\n' "$variant"
    cat "$work/last-command.log"
    exit 2
  fi
  if ! quiet cmake --build "$work/$variant-build" --parallel 4 ||
     ! quiet cmake --install "$work/$variant-build"; then
    printf 'SETUP ERROR: Build/install (%s)\n' "$variant"
    cat "$work/last-command.log"
    exit 2
  fi
done

cat >"$work/core_smoke.cpp" <<'CODE'
#include <Workers/runtime/domain_tree.hpp>
#include <Workers/runtime/supervisor.hpp>
int main() {
  Workers::runtime::Supervisor supervisor;
  return supervisor.domain_state(supervisor.root()).has_value() ? 0 : 1;
}
CODE
# Consumer syntax check against installed headers only; no implicit source includes.
check 'REL-02 process-OFF install supports core public Supervisor API' \
  quiet g++ -std=c++20 -fsyntax-only -I"$work/core-install/include" "$work/core_smoke.cpp"

cat >"$work/backend_smoke.cpp" <<'CODE'
#include <Workers/runtime/real_backend_integration.hpp>
#include <type_traits>
static_assert(!std::is_copy_constructible_v<Workers::runtime::RealBackendIntegration>);
int main() { return 0; }
CODE
check 'REL-02 process-OFF installed public headers compile independently' \
  quiet g++ -std=c++20 -fsyntax-only -I"$work/core-install/include" "$work/backend_smoke.cpp"
check 'REL-02 process-ON installed backend adapter headers compile independently' \
  quiet g++ -std=c++20 -fsyntax-only -I"$work/process-install/include" "$work/backend_smoke.cpp"

cat >"$work/package_check.cmake" <<'CODE'
cmake_minimum_required(VERSION 3.25)
project(WorkersPackageQualification LANGUAGES CXX)
find_package(Workers 1.0.0 EXACT REQUIRED CONFIG PATHS "${PACKAGE_DIR}" NO_DEFAULT_PATH)
if(EXISTS "${PACKAGE_DIR}/../SyError/SyErrorConfig.cmake")
  file(REAL_PATH "${PACKAGE_DIR}/../SyError" expected_syerror)
  file(REAL_PATH "${SyError_DIR}" actual_syerror)
  if(NOT actual_syerror STREQUAL expected_syerror)
    message(FATAL_ERROR "Bundled SyError resolved outside the installed prefix")
  endif()
endif()
if(NOT Workers_VERSION STREQUAL "1.0.0")
  message(FATAL_ERROR "Wrong installed version: ${Workers_VERSION}")
endif()
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE Workers::Workers)
CODE
mkdir -p "$work/consumer"
cp "$work/package_check.cmake" "$work/consumer/CMakeLists.txt"
cp "$work/core_smoke.cpp" "$work/consumer/main.cpp"
# Resolve the exact candidate from each fresh prefix; no system package fallback.
for variant in core process; do
  check "REL-01 $variant installed CMake package resolves 1.0.0 EXACT" \
    quiet cmake -S "$work/consumer" -B "$work/consumer-$variant-build" -G Ninja \
    -DPACKAGE_DIR="$work/$variant-install/lib/cmake/Workers"
  check "REL-02 $variant installed consumer builds and runs" \
    quiet bash -c 'cmake --build "$1" && "$1/consumer"' _ "$work/consumer-$variant-build"
done
mkdir -p "$work/consumer-reject"
cat > "$work/consumer-reject/CMakeLists.txt" <<'CODE'
cmake_minimum_required(VERSION 3.25)
project(WorkersOldVersionRejection LANGUAGES CXX)
find_package(Workers 0.6.0 EXACT QUIET CONFIG PATHS "${PACKAGE_DIR}" NO_DEFAULT_PATH)
if(Workers_FOUND)
  message(FATAL_ERROR "Legacy 0.6.0 EXACT unexpectedly resolved to ${Workers_VERSION}")
endif()
CODE
for variant in core process; do
  check "REL-01 $variant installed package rejects 0.6.0 EXACT" \
    quiet cmake -S "$work/consumer-reject" -B "$work/reject-$variant-build" -G Ninja \
    -DPACKAGE_DIR="$work/$variant-install/lib/cmake/Workers"
  check "REL-02 $variant installed license matches source" \
    cmp -s "$root/LICENSE" "$work/$variant-install/share/Workers/LICENSE"
  check "REL-02 $variant installed VERSION matches source" \
    cmp -s "$root/VERSION" "$work/$variant-install/share/Workers/VERSION"
done
# Permit only public installed headers, known libraries, CMake config and
# release metadata. Test fixtures, debug counters and build-tree files must
# not be present. The independent installed API matrix checks exact headers.
install_inventory() {
  local prefix="$1" variant="$2" rel
  while IFS= read -r -d '' rel; do
    rel="${rel#"$prefix/"}"
    case "$rel" in
      include/Workers/*.hpp) [[ -f "$root/$rel" ]] || return 1 ;;
      lib/libWorkers.so|lib/libWorkers.so.1|lib/libWorkers.so.1.0.0|lib/cmake/Workers/WorkersConfig.cmake|lib/cmake/Workers/WorkersConfigVersion.cmake|lib/cmake/Workers/WorkersTargets.cmake|lib/cmake/Workers/WorkersTargets-release.cmake|share/Workers/LICENSE|share/Workers/VERSION) ;;
      include/syerror/SyError.hpp|lib/cmake/SyError/SyErrorTargets.cmake|lib/cmake/SyError/SyErrorConfig.cmake|lib/cmake/SyError/SyErrorConfigVersion.cmake|share/licenses/SyError/LICENSE) ;;
      lib/libworkers_process.a|bin/workers_policy_launcher|lib/workers_isolation_launcher-1.0.0) [[ "$variant" == process ]] || return 1 ;;
      *) printf 'Unexpected installed file: %s\n' "$rel"; return 1 ;;
    esac
  done < <(find "$prefix" \( -type f -o -type l \) -print0)
}
for variant in core process; do
  check "REL-02 $variant installation contains no unexpected development files" \
    install_inventory "$work/$variant-install" "$variant"
done

check 'REL-02 process-OFF package excludes unprovided process headers' \
  not_exists "$work/core-install/include/Workers/process/process_worker.hpp"
check 'REL-02 process-ON package provides ProcessWorker public API' \
  exists "$work/process-install/include/Workers/process/process_worker.hpp"
check 'REL-02 process-OFF package excludes policy launcher' \
  not_exists "$work/core-install/bin/workers_policy_launcher"
check 'REL-02 process-ON package provides executable policy launcher' \
  test -x "$work/process-install/bin/workers_policy_launcher"

check 'REL-02 process-OFF excludes isolation launcher' \
  not_exists "$work/core-install/lib/workers_isolation_launcher-1.0.0"
check 'REL-02 process-ON provides executable isolation launcher' \
  test -x "$work/process-install/lib/workers_isolation_launcher-1.0.0"
mkdir -p "$work/consumer-control"
cat > "$work/consumer-control/CMakeLists.txt" <<'CODE'
cmake_minimum_required(VERSION 3.25)
project(WorkersPackageControl LANGUAGES CXX)
find_package(Workers REQUIRED CONFIG PATHS "${PACKAGE_DIR}" NO_DEFAULT_PATH)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE Workers::Workers)
CODE
cat > "$work/consumer-control/main.cpp" <<'CODE'
#include <Workers/Workers.hpp>
#include <sys/syscall.h>
#include <cerrno>
int main() {
  Workers::Supervisor supervisor;
  Workers::Isolation isolation(supervisor);
  auto domain = supervisor.create_domain(supervisor.root(), Workers::runtime::CapabilitySet::of({Workers::runtime::Capability::create_domain}));
  if (!domain || !supervisor.start_domain(*domain)) return 1;
  Workers::IsolationPolicy policy;
  policy.deny_syscall(SYS_getppid, EPERM);
  policy.require(Workers::IsolationRestriction::close_inherited_fds);
  auto result = isolation.launch(*domain, policy, "/bin/sleep", {"5"});
  if (result.status != Workers::IsolationLaunchStatus::enforced || !result.child_pid || !isolation.has_kernel_attestation(*domain)) return 2;
  return isolation.stop(*domain) ? 0 : 3;
}
CODE
check 'REL-02 installed process-ON CMake target builds and runs downstream consumer' \
  quiet bash -c 'cmake -S "$1" -B "$2" -G Ninja -DPACKAGE_DIR="$3/lib/cmake/Workers" && cmake --build "$2" && "$2/consumer"' \
  _ "$work/consumer-control" "$work/consumer-control-build" "$work/process-install"
check 'REL-03 current release has explicit qualification criteria' \
  exists "$root/docs/acceptance.md"
check 'REL-03 current release has explicit scope/release notes' \
  exists "$root/CHANGELOG.md"

printf 'SUMMARY: %d PASS, %d RED; required GREEN: 29 PASS and 0 RED\n' "$pass" "$red"
if (( red > 0 || pass != 29 )); then exit 1; fi
