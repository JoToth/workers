#!/usr/bin/env bash
# Diagnostic preflight only. No package installation, network fetch, cgroup
# mutation, qualification bypass, or release authorization.
set -euo pipefail
export LC_ALL=C
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
source "$root/tests/qualification/qualification_path.sh"
(( $# == 0 )) || { echo 'Usage: tests/qualification/check_release_environment.sh' >&2; exit 2; }
reports=${WORKERS_PREFLIGHT_REPORT_DIR:-$root/build/release-environment-reports}
mkdir -p -- "$reports"
reports=$(cd -- "$reports" && pwd -P)
run=$(mktemp -d "$reports/run-XXXXXXXX")
summary="$run/summary.txt"
tsv="$run/summary.tsv"
printf 'Workers 1.0.0 environment preflight (diagnostic only)\nRun: %s\n' "$run" > "$summary"
printf 'check\tstatus\texit_code\tlog\n' > "$tsv"
blocked=0
check() {
    local name=$1 rc status
    shift
    if "$@" > "$run/$name.log" 2>&1; then rc=0; status=READY
    else rc=$?; status=BLOCKED; blocked=$((blocked+1)); fi
    printf '%-28s %s (exit %s)\n' "$name" "$status" "$rc" >> "$summary"
    printf '%s\t%s\t%s\t%s\n' "$name" "$status" "$rc" "$name.log" >> "$tsv"
    if (( rc != 0 )); then sed 's/^/  /' "$run/$name.log" >> "$summary"; fi
}
check_tools() {
    local rc=0 tool
    for tool in cmake ctest c++ g++ gcov git nm readelf ldd tar gzip unzip flock df du timeout pkg-config openssl doxygen systemd-run findmnt; do
        command -v "$tool" || { echo "Missing tool: $tool"; rc=1; }
    done
    cmake --version || rc=1
    c++ --version || rc=1
    gcov --version || rc=1
    pkg-config --exists libxml-2.0 zlib || { echo 'Missing libxml2/zlib development packages'; rc=1; }
    return "$rc"
}
check_host() {
    local rc=0
    [[ $(uname -s) == Linux ]] || { echo 'Linux host required'; rc=1; }
    (( EUID != 0 )) || { echo 'Full maintainer qualification requires an ordinary user, not root'; rc=1; }
    [[ -z ${LD_PRELOAD:-}${LD_LIBRARY_PATH:-}${LD_AUDIT:-}${GCOV_PREFIX:-}${GCOV_PREFIX_STRIP:-} ]] || { echo 'Unset loader/coverage overrides'; rc=1; }
    local jobs=${WORKERS_BUILD_JOBS:-8}
    if ! [[ $jobs =~ ^[1-9][0-9]?$ ]] || (( jobs > 64 )); then echo 'WORKERS_BUILD_JOBS must be 1..64'; rc=1; fi
    df -h -- "$root" "$run" || rc=1
    local available
    available=$(df -B1 --output=avail "$root" | tail -1) || return 1
    if ! [[ $available =~ ^[[:space:]]*[0-9]+[[:space:]]*$ ]] || (( available < 1610612736 )); then
        echo 'Less than 1.5 GiB free on the candidate filesystem (existing host preflight minimum)'; rc=1
    fi
    return "$rc"
}
# Each dependency is configured independently so one missing package does not
# hide another. Only genuine installed packages or an explicit local Catch2
# source tree are used. The CMake probe also compiles and links a small consumer.
probe_package() {
    local dep=$1 src="$run/probe-source" build="$run/probe-$1"
    local -a args=()
    if [[ $dep == Catch2 && -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then
        local catch_source
        catch_source=$(realpath -e -- "$WORKERS_R03_CATCH2_SOURCE") || return 1
        [[ -f $catch_source/CMakeLists.txt ]] || { echo 'Invalid local Catch2 source'; return 1; }
        args+=(-DLOCAL_CATCH2="$catch_source")
    fi
    cmake -S "$src" -B "$build" -DPROBE="$dep" -DFETCHCONTENT_FULLY_DISCONNECTED=ON "${args[@]}" || return 1
    cmake --build "$build" --parallel 2 || return 1
    "$build/probe" || return 1
}
check_broker() {
    local rc=0 tool
    for tool in mosquitto mosquitto_passwd; do command -v "$tool" || { echo "Missing $tool"; rc=1; }; done
    return "$rc"
}
check_tsan_openssl() {
    # U15 diagnosis needs an actual instrumented dependency. This static
    # check is not proof of correct instrumentation or runtime resolution.
    [[ -n ${WORKERS_TSAN_OPENSSL_ROOT:-} ]] || { echo 'Set WORKERS_TSAN_OPENSSL_ROOT for the unresolved U15 TLS diagnosis'; return 1; }
    local prefix dir lib symbols count=0
    prefix=$(realpath -e -- "$WORKERS_TSAN_OPENSSL_ROOT") || return 1
    [[ -f $prefix/include/openssl/ssl.h ]] || { echo 'Missing OpenSSL headers'; return 1; }
    for dir in "$prefix/lib" "$prefix/lib64"; do
        [[ -f $dir/libssl.so && -f $dir/libcrypto.so ]] || continue
        count=$((count+1))
        for lib in "$dir/libssl.so" "$dir/libcrypto.so"; do
            lib=$(realpath -e -- "$lib") || return 1
            [[ $lib == "$prefix/"* ]] || { echo "Library outside prefix: $lib"; return 1; }
            symbols=$(nm -D --undefined-only "$lib") || return 1
            [[ $symbols == *'__tsan_init'* && $symbols == *'__tsan_read'* && $symbols == *'__tsan_write'* ]] || { echo "No expected TSan symbols: $lib"; return 1; }
            printf '%s\n' "$lib"
        done
    done
    (( count == 1 )) || { echo 'Missing or ambiguous OpenSSL shared library directory'; return 1; }
}
source "$root/tests/qualification/qualification_fixture_checks.sh"

check_fixtures() {
    local dir=${WORKERS_QUALIFICATION_DATA:-}
    [[ -n $dir && -d $dir && -s $dir/SHA256SUMS ]] || { echo 'Missing private fixture directory / SHA256SUMS (WORKERS_QUALIFICATION_DATA)'; return 1; }
    (cd -- "$dir" && sha256sum --quiet -c SHA256SUMS &&
      test -s V1.0.0-R06-FINAL-RUNTIME-EVIDENCE-20261214.tar.gz &&
      test -s V1.0.0-R06A-PERFORMANCE-RAW.tsv.gz) || return 1
}
mkdir -p "$run/probe-source"
cat > "$run/probe-source/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(WorkersDependencyProbe LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(PROBE STREQUAL "SyError")
  find_package(SyError 1.0 EXACT CONFIG REQUIRED)
  add_executable(probe syerror.cpp)
  target_link_libraries(probe PRIVATE SyError::SyError)
elseif(PROBE STREQUAL "Catch2")
  find_package(Catch2 3 QUIET CONFIG)
  if(NOT Catch2_FOUND)
    if(NOT LOCAL_CATCH2)
      message(FATAL_ERROR "Catch2 v3 unavailable; install it or supply WORKERS_R03_CATCH2_SOURCE")
    endif()
    add_subdirectory("${LOCAL_CATCH2}" catch2)
  endif()
  add_executable(probe catch.cpp)
  target_link_libraries(probe PRIVATE Catch2::Catch2WithMain)
elseif(PROBE STREQUAL "OpenSSL")
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
  add_executable(probe ssl.cpp)
  target_link_libraries(probe PRIVATE OpenSSL::SSL OpenSSL::Crypto)
elseif(PROBE STREQUAL "Mosquitto")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(Mosquitto REQUIRED IMPORTED_TARGET libmosquitto>=2.0)
  add_executable(probe mqtt.cpp)
  target_link_libraries(probe PRIVATE PkgConfig::Mosquitto)
else()
  message(FATAL_ERROR "Unknown probe")
endif()
CMAKE
cat > "$run/probe-source/syerror.cpp" <<'CPP'
#include <syerror/SyError.hpp>
int main() { return 0; }
CPP
cat > "$run/probe-source/catch.cpp" <<'CPP'
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_version_macros.hpp>
static_assert(CATCH_VERSION_MAJOR == 3);
TEST_CASE("Dependency probe") { REQUIRE(2 + 2 == 4); }
CPP
cat > "$run/probe-source/ssl.cpp" <<'CPP'
#include <openssl/ssl.h>
int main() { auto* ctx = SSL_CTX_new(TLS_method()); if (!ctx) return 1; SSL_CTX_free(ctx); return 0; }
CPP
cat > "$run/probe-source/mqtt.cpp" <<'CPP'
#include <mosquitto.h>
int main() { if (mosquitto_lib_init() != MOSQ_ERR_SUCCESS) return 1; return mosquitto_lib_cleanup() != MOSQ_ERR_SUCCESS; }
CPP
check host check_host
check tools check_tools
check syerror probe_package SyError
check catch2 probe_package Catch2
check openssl probe_package OpenSSL
check libmosquitto probe_package Mosquitto
check broker check_broker
check tsan-openssl check_tsan_openssl
check cgroup-topology check_cgroups
check private-fixtures check_fixtures
printf '\nBlocked checks: %s\n' "$blocked" >> "$summary"
if (( blocked == 0 )); then printf 'Overall: READY FOR QUALIFICATION ATTEMPT (not qualified)\n' >> "$summary"; rc=0
else printf 'Overall: BLOCKED (not qualified)\n' >> "$summary"; rc=3; fi
printf 'No release gate was run or waived.\n' >> "$summary"
tmp=$(mktemp "$reports/.latest-XXXXXXXX")
cp -- "$summary" "$tmp"; mv -f -- "$tmp" "$reports/latest-summary.txt"
cat "$summary"
exit "$rc"
