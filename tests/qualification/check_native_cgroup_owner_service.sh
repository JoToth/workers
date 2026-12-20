#!/usr/bin/env bash
# GREEN candidate: both installed application modes in a disposable delegated host fixture.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
mode=${1:-host}; [[ $# -le 1 && ( $mode == host || $mode == --local ) ]] || exit 2
reports="$root/build/native-cgroup-owner-service-reports"; mkdir -p "$reports"
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"; phase=manifest
finish(){ local rc=$? verdict=FAILED tmp; trap - EXIT; if [[ $phase == complete && $rc == 0 ]]; then if [[ $mode == host ]]; then verdict=OWNER-SERVICE-FIXTURE-PASSED; else verdict=LOCAL-CONTROLS-PASSED; fi; elif [[ $rc == 0 ]]; then rc=9; fi; if [[ $phase == build && -f $run/build.log ]]; then tail -n 50 "$run/build.log" >> "$summary"; fi; printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"; tmp=$(mktemp "$reports/.latest-XXXXXXXX"); cp "$summary" "$tmp"; mv -f "$tmp" "$reports/latest-summary.txt"; cat "$summary"; exit "$rc"; }
trap finish EXIT
printf 'Workers v1.0.0 Slice 05c owner service GREEN candidate (external authority deployment NOT qualified)\nRun: %s\nUTC: %s\nMode: %s\nBuild mode: clean\n' "$run" "$(date -u +%FT%TZ)" "$mode" > "$summary"
if ! (cd "$root" && sha256sum -c RELEASE-SHA256.txt) > "$run/manifest.log" 2>&1; then cat "$run/manifest.log" >> "$summary"; exit 9; fi
printf 'PASS: current candidate source/test/runner manifest\n' >> "$summary"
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
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_service/startup_contract.cpp" -o "$run/startup-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_application/cli_contract.cpp" -o "$run/cli-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_service/exchange_contract.cpp" -o "$run/exchange-contract"
} > "$run/build.log" 2>&1
echo 'PASS: clean Release build, installation and application' >> "$summary"
phase=linkage
app="$run/application/secure_sandbox"; child="$run/application/secure_sandbox_child"
ldd "$app" > "$run/application.ldd"; cat "$run/application.ldd" >> "$summary"
linked=$(awk '$1=="libWorkers.so.1" && $2=="=>" {print $3}' "$run/application.ldd")
[[ -n $linked && $(realpath "$linked") == "$(realpath "$run/install/lib/libWorkers.so.1")" ]] || exit 9
echo 'PASS: exact fresh installed library' >> "$summary"
phase=controls
unset WORKERS_TEST_DELEGATED_CGROUP_ROOT
rc=0; timeout 15s "$app" "$child" > "$run/baseline.stdout" 2> "$run/baseline.stderr" || rc=$?
cat "$run/baseline.stdout" "$run/baseline.stderr" >> "$summary"
[[ $rc == 0 && $(<"$run/baseline.stdout") == 'seccomp_denied=1 child_reaped=1' && ! -s $run/baseline.stderr ]] || exit 9
echo 'PASS: baseline seccomp control' >> "$summary"
phase=contract
contract="$run/exchange-contract"
rc=0; "$run/startup-contract" "$app" "$child" > "$run/startup.log" 2>&1 || rc=$?
cat "$run/startup.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: owner service startup and refusal controls 10/10' "$run/startup.log" || exit 9
rc=0; "$run/cli-contract" "$app" > "$run/client-cli.log" 2>&1 || rc=$?
cat "$run/client-cli.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: owner CLI refusal controls 12/12' "$run/client-cli.log" || exit 9
rc=0; ctest --test-dir "$run/application" --output-on-failure -R '^(baseline-control|inherited-fd|fail-closed|unknown-option)$' > "$run/legacy.log" 2>&1 || rc=$?
cat "$run/legacy.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fq '100% tests passed, 0 tests failed out of 4' "$run/legacy.log" || exit 9
if [[ $mode == host ]]; then
  (( EUID != 0 )) || { echo 'BLOCKED: normal user required' >> "$summary"; exit 9; }
  command -v systemd-run >/dev/null || { echo 'BLOCKED: systemd user manager required for disposable fixture' >> "$summary"; exit 9; }
  rc=0; timeout 100s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$contract" host "$app" "$child" > "$run/kernel.log" 2>&1 || rc=$?
  cat "$run/kernel.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'CONTROL PASS: actual requester and owner share finite ancestor; owner singleton' "$run/kernel.log" &&
    grep -Fxq 'PASS: installed owner service executed fixed kernel workload and reported completion' "$run/kernel.log" &&
    grep -Fxq 'PASS: shared ancestor and sibling unchanged; owner leaf restored' "$run/kernel.log" &&
    grep -Fxq 'PASS: all test children reaped; disposable fixture removed; parent delegation unchanged' "$run/kernel.log" &&
    grep -Fxq 'PASS: installed application owner service kernel contract (external authority deployment not qualified)' "$run/kernel.log" || exit 9
else
  rc=0; "$contract" local "$app" "$child" > "$run/local.log" 2>&1 || rc=$?
  cat "$run/local.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'PASS: authenticated request fails closed without authorized workload' "$run/local.log" || exit 9
  echo 'LOCAL: real owner workload kernel fixture NOT RUN' >> "$summary"
fi
echo 'External policy-owner deployment: NOT QUALIFIED; 05c remains open' >> "$summary"
phase=complete
exit 0
