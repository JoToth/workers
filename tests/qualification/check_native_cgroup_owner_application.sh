#!/usr/bin/env bash
# Genuine installed application behavior test. No cgroup or system policy writes.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
reports="$root/build/native-cgroup-owner-application-reports"; mkdir -p "$reports"
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"; phase=manifest
finish(){ local rc=$? verdict=FAILED tmp; trap - EXIT; if [[ $phase == contract && $rc == 0 ]]; then verdict=APPLICATION-CONTRACT-PASSED; elif [[ $rc == 0 ]]; then rc=9; fi; if [[ $phase == build && -f $run/build.log ]]; then tail -n 50 "$run/build.log" >> "$summary"; fi; printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"; tmp=$(mktemp "$reports/.latest-XXXXXXXX"); cp "$summary" "$tmp"; mv -f "$tmp" "$reports/latest-summary.txt"; cat "$summary"; exit "$rc"; }
trap finish EXIT
printf 'Workers v1.0.0 Slice 05c explicit owner application integration GREEN candidate\nRun: %s\nUTC: %s\nBuild mode: clean\nNo cgroup writes, external policy changes, or real workload launch.\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
if ! (cd "$root" && sha256sum -c RELEASE-SHA256.txt) > "$run/manifest.log" 2>&1; then cat "$run/manifest.log" >> "$summary"; exit 9; fi
echo 'PASS: current candidate source/test/runner manifest' >> "$summary"
phase=environment
if [[ -n ${LD_PRELOAD:-} || -n ${LD_LIBRARY_PATH:-} || -n ${LD_AUDIT:-} ]]; then echo 'BLOCKED: external loader override' >> "$summary"; exit 9; fi
jobs=${WORKERS_BUILD_JOBS:-4}; [[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 9
phase=build
{
cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include -DCMAKE_INSTALL_PREFIX="$run/install"
cmake --build "$run/production" --parallel "$jobs"
cmake --install "$run/production"
cmake -S "$root/examples/applications/secure_sandbox" -B "$run/application" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers"
cmake --build "$run/application" --parallel "$jobs"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_socket/host_client.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o "$run/reference"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_application/contract.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o "$run/contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_application/cli_contract.cpp" -o "$run/cli-contract"
} > "$run/build.log" 2>&1
echo 'PASS: clean Release build, installation and consumers' >> "$summary"
phase=linkage
app="$run/application/secure_sandbox"
for bin in "$app" "$run/reference" "$run/contract"; do
 ldd "$bin" > "$run/$(basename "$bin").ldd"; cat "$run/$(basename "$bin").ldd" >> "$summary"
 linked=$(awk '$1=="libWorkers.so.1" && $2=="=>" {print $3}' "$run/$(basename "$bin").ldd")
 [[ -n $linked && $(realpath "$linked") == "$(realpath "$run/install/lib/libWorkers.so.1")" ]] || exit 9
done
echo 'PASS: exact fresh installed library' >> "$summary"
phase=contract; rc=0
timeout 25s "$run/contract" "$run/reference" "$app" > "$run/contract.log" 2>&1 || rc=$?
cat "$run/contract.log" >> "$summary"
if [[ $(grep -Fxc 'CONTROL PASS: installed reference owner client completion and refusal' "$run/contract.log" || :) != 1 ]]; then exit 9; fi
if [[ $rc == 0 && $(grep -Fxc 'PASS: installed application explicit owner completion and refusal (2/2; no cgroup evidence)' "$run/contract.log" || :) == 1 ]]; then
  extra_rc=0
  "$run/cli-contract" "$app" > "$run/cli-contract.log" 2>&1 || extra_rc=$?
  cat "$run/cli-contract.log" >> "$summary"
  [[ $extra_rc == 0 ]] && grep -Fxq 'PASS: owner CLI refusal controls 12/12' "$run/cli-contract.log" || exit 9
  echo 'External policy-owner deployment: NOT QUALIFIED; 05c remains open' >> "$summary"
  exit 0
fi
exit 9
