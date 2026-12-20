#!/usr/bin/env bash
# Fresh core and combined installed packages; no service, broker or delegated cgroup.
set -euo pipefail
export LC_ALL=C
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
[[ $# == 3 ]] || { echo 'Usage: check_installed_lifecycle.sh WORK EVIDENCE VALIDATOR' >&2; exit 2; }
work=$1 evidence=$2 validator=$3 jobs=${WORKERS_BUILD_JOBS:-16}
[[ $jobs =~ ^[1-9][0-9]?$ ]] && ((jobs<=64)) || exit 2
[[ ! -e $work && ! -L $work && ! -e $evidence && ! -L $evidence && -x $validator ]] || { echo 'FAIL: lifecycle work and evidence must be fresh' >&2; exit 2; }
mkdir -p "$work" "$evidence"
work=$(realpath "$work"); evidence=$(realpath "$evidence"); validator=$(realpath "$validator")
for mode in core combined; do
  enabled=OFF; [[ $mode == core ]] || enabled=ON
  dir="$work/$mode"; prefix="$dir/install"; consumer="$dir/consumer"; report="$evidence/$mode"
  mkdir -p "$report"
  printf 'Building fresh %s installed lifecycle package\n' "$mode"
  cmake -S "$root" -B "$dir/library" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DCMAKE_CXX_EXTENSIONS=OFF \
    -DWORKERS_ENABLE_PROCESS_RUNTIME="$enabled" -DWORKERS_ENABLE_TLS="$enabled" \
    -DWORKERS_ENABLE_MULTINODE=ON -DWORKERS_ENABLE_TCP=ON -DWORKERS_ENABLE_MQTT=OFF \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$prefix" |& tee "$report/configure-library.log"
  cmake --build "$dir/library" --parallel "$jobs" |& tee "$report/build-library.log"
  cmake --install "$dir/library" |& tee "$report/install.log"
  cp "$dir/library/CMakeCache.txt" "$report/library-cache.txt"
  rm -rf -- "$dir/library"
  lib="$prefix/lib/libWorkers.so.1.0.0"
  [[ -f $lib ]] || { echo 'FAIL: installed shared artifact missing' >&2; exit 1; }
  readelf -d --wide "$lib" > "$report/elf-dynamic.txt"
  if grep -Eq 'NEEDED.*(libasan|libubsan|libtsan|libgcov|libmosquitto)' "$report/elf-dynamic.txt"; then
    echo 'FAIL: unexpected instrumentation or MQTT dependency' >&2; exit 1
  fi
  artifacts=("$lib")
  [[ $enabled == OFF ]] || artifacts+=("$prefix/lib/libworkers_process.a")
  sha256sum "${artifacts[@]}" > "$report/artifact-hashes.txt"
  cmake -S "$root/tests/compat/installed_lifecycle" -B "$consumer" -DCMAKE_BUILD_TYPE=Release \
    -DWorkers_DIR="$prefix/lib/cmake/Workers" -DEXPECT_PROCESS="$enabled" \
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF |& tee "$report/configure-consumer.log"
  mapfile -t actual < "$consumer/installed-artifacts.txt"
  [[ ${#actual[@]} == ${#artifacts[@]} ]] || { echo 'FAIL: installed artifact inventory mismatch' >&2; exit 1; }
  for i in "${!actual[@]}"; do
    [[ -f ${actual[$i]} && $(realpath "${actual[$i]}") == $(realpath "${artifacts[$i]}") ]] || { echo 'FAIL: wrong imported artifact' >&2; exit 1; }
  done
  cp "$consumer/installed-artifacts.txt" "$report/"
  cmake --build "$consumer" --parallel "$jobs" |& tee "$report/build-consumer.log"
  cp "$consumer/CMakeCache.txt" "$report/consumer-cache.txt"
  # Core uses dladdr in-process; also check every mixed archive/shared loader
  # resolution, including both link orders, before running the lifecycle tests.
  mapfile -t binaries < "$consumer/shared-consumers.txt"
  expected=1; [[ $enabled == OFF ]] || expected=7
  [[ ${#binaries[@]} == "$expected" ]] || { echo 'FAIL: shared consumer inventory mismatch' >&2; exit 1; }
  for binary in "${binaries[@]}"; do
    [[ -x $binary && $(realpath "$binary") == "$consumer/"* ]] || { echo 'FAIL: unexpected consumer executable' >&2; exit 1; }
    link_report="$report/$(basename "$binary").linkage.txt"
    ldd "$binary" > "$link_report"
    mapfile -t resolved < <(sed -nE 's/^[[:space:]]*libWorkers\.so\.1[[:space:]]+=>[[:space:]]+(.*)[[:space:]]+\(0x[0-9a-fA-F]+\)[[:space:]]*$/\1/p' "$link_report")
    [[ ${#resolved[@]} == 1 && -f ${resolved[0]} && $(realpath "${resolved[0]}") == $(realpath "$lib") ]] && ! grep -Fq 'not found' "$link_report" || { echo 'FAIL: wrong or unresolved shared consumer library' >&2; exit 1; }
  done
  ctest --test-dir "$consumer" --no-tests=error --output-on-failure --output-junit "$report/results.xml" -j 1 |& tee "$report/ctest.log"
  cp "$consumer/Testing/Temporary/LastTest.log" "$report/LastTest.log"
  "$validator" --lifecycle "$mode" "$report/ctest.log" "$report/LastTest.log" |& tee "$report/validated.log"
  sha256sum --quiet -c "$report/artifact-hashes.txt"
  rm -rf -- "$dir"
done
echo 'PASS: fresh installed lifecycle gate (30/30 CTest contracts; core and combined; MQTT OFF)'
