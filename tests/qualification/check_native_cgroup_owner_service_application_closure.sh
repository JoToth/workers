#!/usr/bin/env bash
# Application-only coverage and complete legacy regression; no library changes.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
mode=${1:-host}; [[ $# -le 1 && ( $mode == host || $mode == --local ) ]] || exit 2
reports="$root/build/native-cgroup-owner-service-application-closure-reports"; mkdir -p "$reports"
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"; phase=manifest
finish(){ local rc=$? verdict=FAILED tmp; trap - EXIT; if [[ $phase == complete && $rc == 0 ]]; then if [[ $mode == host ]]; then verdict=APPLICATION-COVERAGE-CLOSURE-PASSED; else verdict=LOCAL-APPLICATION-COVERAGE-CLOSURE-PASSED; fi; elif [[ $rc == 0 ]]; then rc=9; fi; if [[ $phase == build && -f $run/build.log ]]; then tail -n 50 "$run/build.log" >> "$summary"; fi; printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"; tmp=$(mktemp "$reports/.latest-XXXXXXXX"); cp "$summary" "$tmp"; mv -f "$tmp" "$reports/latest-summary.txt"; cat "$summary"; exit "$rc"; }
trap finish EXIT
printf 'Workers v1.0.0 Slice 05c owner service application coverage closure and regression (external authority deployment NOT qualified)\nRun: %s\nUTC: %s\nMode: %s\nBuild mode: clean\n' "$run" "$(date -u +%FT%TZ)" "$mode" > "$summary"
if ! (cd "$root" && sha256sum -c RELEASE-SHA256.txt) > "$run/manifest.log" 2>&1; then cat "$run/manifest.log" >> "$summary"; exit 9; fi
printf 'PASS: owner service application gate source/test/runner manifest\n' >> "$summary"
phase=environment
if [[ -n ${LD_PRELOAD:-} || -n ${LD_LIBRARY_PATH:-} || -n ${LD_AUDIT:-} || -n ${GCOV_PREFIX:-} || -n ${GCOV_PREFIX_STRIP:-} ]]; then echo 'BLOCKED: external loader override' >> "$summary"; exit 9; fi
jobs=${WORKERS_BUILD_JOBS:-4}; [[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 9
phase=build
{
cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include -DCMAKE_INSTALL_PREFIX="$run/install"
cmake --build "$run/production" --parallel "$jobs"
cmake --install "$run/production"
cmake -S "$root/examples/applications/secure_sandbox" -B "$run/application" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=g++ -DCMAKE_CXX_FLAGS="--coverage -fprofile-update=atomic" -DCMAKE_EXE_LINKER_FLAGS=--coverage -DWorkers_DIR="$run/install/lib/cmake/Workers" -DWORKERS_OWNER_LAUNCH_FIXTURE=OFF
cmake --build "$run/application" --parallel "$jobs"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic "$root/tests/release/native_cgroup_owner_service/observation_child.cpp" -o "$run/observation-failure"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -DWORKERS_TEST_DELAY "$root/tests/release/native_cgroup_owner_service/observation_child.cpp" -o "$run/observation-delay"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_socket/host_client.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o "$run/reference"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_service/result_contract.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o "$run/result-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -shared -fPIC "$root/tests/release/native_cgroup_owner_service/observation_wait_fault.cpp" -ldl -o "$run/observation-wait-fault.so"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_service/application_probe_contract.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o "$run/application-probe-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_service/application_controls.cpp" -o "$run/application-controls"
} > "$run/build.log" 2>&1
echo 'PASS: clean Release library install and Debug coverage application build' >> "$summary"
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
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_service/exchange_contract.cpp" -o "$run/exchange-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_service/startup_contract.cpp" -o "$run/startup-contract"
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror "$root/tests/release/native_cgroup_owner_application/cli_contract.cpp" -o "$run/cli-contract"
contract="$run/exchange-contract"
rc=0; "$run/startup-contract" "$app" "$child" > "$run/startup.log" 2>&1 || rc=$?
cat "$run/startup.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: owner service startup and refusal controls 10/10' "$run/startup.log" || exit 9
rc=0; "$run/cli-contract" "$app" > "$run/client-cli.log" 2>&1 || rc=$?
cat "$run/client-cli.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: owner CLI refusal controls 12/12' "$run/client-cli.log" || exit 9
if [[ $mode == host ]]; then
  (( EUID != 0 )) || { echo 'BLOCKED: normal user required' >> "$summary"; exit 9; }
  command -v systemd-run >/dev/null || { echo 'BLOCKED: systemd user manager required for disposable fixture' >> "$summary"; exit 9; }
  # Complete historical six-case inventory, including real network and resource controls.
  rc=0; timeout 150s "$root/tests/qualification/run_with_delegated_cgroup.sh" ctest --test-dir "$run/application" --no-tests=error --verbose > "$run/legacy.log" 2>&1 || rc=$?
  cat "$run/legacy.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fq '100% tests passed, 0 tests failed out of 6' "$run/legacy.log" || exit 9
  for case in baseline-control inherited-fd network-isolation resource-limits fail-closed unknown-option; do
    [[ $(grep -Fc "CONTRACT PASS $case" "$run/legacy.log") == 1 ]] || exit 9
  done
  echo 'PASS: complete original Secure Sandbox regression 6/6' >> "$summary"
  rc=0; timeout 100s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$contract" host "$app" "$child" > "$run/kernel.log" 2>&1 || rc=$?
  cat "$run/kernel.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'CONTROL PASS: actual requester and owner share finite ancestor; owner singleton' "$run/kernel.log" &&
    grep -Fxq 'PASS: installed owner service executed fixed kernel workload and reported completion' "$run/kernel.log" &&
    grep -Fxq 'PASS: shared ancestor and sibling unchanged; owner leaf restored' "$run/kernel.log" &&
    grep -Fxq 'PASS: all test children reaped; disposable fixture removed; parent delegation unchanged' "$run/kernel.log" &&
    grep -Fxq 'PASS: installed application owner service kernel contract (external authority deployment not qualified)' "$run/kernel.log" || exit 9
else
  rc=0; ctest --test-dir "$run/application" --no-tests=error --output-on-failure -R '^(baseline-control|inherited-fd|fail-closed|unknown-option)$' > "$run/legacy.log" 2>&1 || rc=$?
  cat "$run/legacy.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fq '100% tests passed, 0 tests failed out of 4' "$run/legacy.log" || exit 9
  rc=0; "$contract" local "$app" "$child" > "$run/local.log" 2>&1 || rc=$?
  cat "$run/local.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'PASS: authenticated request fails closed without authorized workload' "$run/local.log" || exit 9
  echo 'LOCAL: real owner workload kernel fixture NOT RUN' >> "$summary"
fi
phase=reference-controls
rc=0; "$run/application-controls" references "$app" "$child" "$run/observation-failure" "$run/observation-delay" > "$run/reference-controls.log" 2>&1 || rc=$?
cat "$run/reference-controls.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: application reference controls 30/30' "$run/reference-controls.log" || exit 9
for bin in "$run/reference" "$run/result-contract" "$run/application-probe-contract"; do
  linked=$(ldd "$bin" | awk '$1=="libWorkers.so.1" && $2=="=>" {print $3}')
  [[ -n $linked && $(realpath "$linked") == "$(realpath "$run/install/lib/libWorkers.so.1")" ]] || exit 9
done
rc=0; timeout 35s "$run/result-contract" "$run/reference" "$app" > "$run/result-contract.log" 2>&1 || rc=$?
cat "$run/result-contract.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: application owner result controls 4/4 (inert operation)' "$run/result-contract.log" || exit 9
phase=observation-controls
rc=0; "$run/application-controls" observation "$child" > "$run/observation-controls.log" 2>&1 || rc=$?
cat "$run/observation-controls.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: application observation controls 2/2 (reference only)' "$run/observation-controls.log" || exit 9
phase=observation-faults
rc=0; "$run/application-controls" faults "$app" "$child" "$run/observation-wait-fault.so" > "$run/wait-faults.log" 2>&1 || rc=$?
cat "$run/wait-faults.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: observation wait faults 2/2 (coverage only)' "$run/wait-faults.log" || exit 9
phase=probe-contracts
rc=0; timeout 20s "$run/application-probe-contract" architecture "$child" > "$run/architecture.log" 2>&1 || rc=$?
cat "$run/architecture.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: existing architecture rejection probe, real seccomp and cleanup' "$run/architecture.log" || exit 9
if [[ $mode == host ]]; then
  rc=0; timeout 60s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$run/application-probe-contract" combined "$child" > "$run/combined.log" 2>&1 || rc=$?
  cat "$run/combined.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'PASS: combined child observations, real kernel policy and cleanup' "$run/combined.log" || exit 9
  rc=0; timeout 60s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$run/application-controls" bootstrap host "$app" "$child" > "$run/bootstrap-refusal.log" 2>&1 || rc=$?
  cat "$run/bootstrap-refusal.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'PASS: native bootstrap refusal, requester unchanged' "$run/bootstrap-refusal.log" || exit 9
elif (( EUID == 0 )); then
  rc=0; "$run/application-controls" bootstrap local "$app" "$child" > "$run/bootstrap-refusal.log" 2>&1 || rc=$?
  cat "$run/bootstrap-refusal.log" >> "$summary"
  [[ $rc == 0 ]] && grep -Fxq 'PASS: native bootstrap refusal, requester unchanged' "$run/bootstrap-refusal.log" || exit 9
else
  echo 'LOCAL: root refusal reference not run as normal user' >> "$summary"
fi
phase=missing-observation-reference
{
  mkdir "$run/missing-observation"
  cd "$run/missing-observation"
  c++ -std=c++20 -O0 --coverage -ffunction-sections -fdata-sections -Wl,--gc-sections -Wall -Wextra -Wpedantic -I "$run/install/include" "$root/tests/release/native_cgroup_owner_service/application_missing_observation_contract.cpp" -o missing-observation
  ./missing-observation
  gcov --json-format missing-observation-application_missing_observation_contract.gcno > gcov.log
  bash "$root/tests/qualification/report_native_application_coverage.sh" missing-observation missing-observation-application_missing_observation_contract.gcov.json.gz "$root/examples/applications/secure_sandbox/main.cpp"
} >> "$summary" 2>&1
phase=owner-failure-reference
{
  bash "$root/tests/qualification/report_native_application_coverage.sh" --selftest
  mkdir "$run/owner-failure"
  cd "$run/owner-failure"
  c++ -std=c++20 -O0 --coverage -Wall -Wextra -Wpedantic -pthread -I "$run/install/include" "$root/tests/release/native_cgroup_owner_service/application_owner_failure_contract.cpp" -L "$run/install/lib" -Wl,-rpath,"$run/install/lib" -lWorkers -o owner-failure
  linked=$(ldd ./owner-failure | awk '$1=="libWorkers.so.1" && $2=="=>" {print $3}')
  [[ -n $linked && $(realpath "$linked") == "$(realpath "$run/install/lib/libWorkers.so.1")" ]]
  if (( EUID == 0 )); then
    ./owner-failure root-refusal
  else
    ./owner-failure expired
    if [[ $mode == host ]]; then
      timeout 35s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$run/application-controls" diagnostic "$run/owner-failure/owner-failure"
    elif grep -Fxq '0::/' /proc/self/cgroup; then
      ./owner-failure local-diagnostic-exception
    fi
  fi
  gcov --json-format owner-failure-application_owner_failure_contract.gcno > gcov.log 2>&1
} >> "$summary" 2>&1
phase=owner-idle-deadline
rc=0; "$run/application-controls" idle "$app" "$child" > "$run/owner-idle-deadline.log" 2>&1 || rc=$?
cat "$run/owner-idle-deadline.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: idle owner service failed at real deadline without request' "$run/owner-idle-deadline.log" || exit 9
phase=application-coverage
rc=0; bash "$root/tests/qualification/report_native_application_coverage.sh" application-build "$run/application" "$root/examples/applications/secure_sandbox" "$run/application-coverage" > "$run/application-coverage.log" 2>&1 || rc=$?
cat "$run/application-coverage.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: both application translation units measured; uncovered lines reported' "$run/application-coverage.log" || exit 9
# Require the previously accepted inventory and all new reachable target lines.
# Full 342/342 remains the final target; this is a progress gate.
bash "$root/tests/qualification/report_native_application_coverage.sh" application-progress "$root/examples/applications/secure_sandbox" "$run/application-coverage" "$mode" >> "$summary"
phase=application-coverage-union
rc=0; bash "$root/tests/qualification/report_native_application_coverage.sh" application-union "$root/examples/applications/secure_sandbox" "$run/application-coverage" "$run/missing-observation" "$run/owner-failure" "$mode" > "$run/application-coverage-union.log" 2>&1 || rc=$?
cat "$run/application-coverage-union.log" >> "$summary"
[[ $rc == 0 ]] && grep -Fxq 'PASS: exact application unique-line union (separate evidence; not a 100% gate)' "$run/application-coverage-union.log" || exit 9
phase=closure-reference-build
{
  install="$run/install"; tests="$root/tests/release/native_cgroup_owner_service"; source="$root/examples/applications/secure_sandbox"
  mkdir "$run/main-reference" "$run/child-reference"
  cd "$run/main-reference"
  wrap_stream=-Wl,--wrap=_ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode
  c++ -std=c++20 -O0 --coverage -fprofile-update=atomic -Wall -Wextra -Wpedantic -pthread -I "$install/include" "$tests/application_closure_main_contract.cpp" -L "$install/lib" -Wl,-rpath,"$install/lib" -lWorkers -Wl,--wrap=geteuid "$wrap_stream" -o closure-main
  cd "$run/child-reference"
  c++ -std=c++20 -O0 --coverage -fprofile-update=atomic -Wall -Wextra -Wpedantic -c "$source/child.cpp" -o child.o
  c++ -std=c++20 -O0 -Wall -Wextra -Wpedantic -c "$tests/application_closure_child_fault.cpp" -o fault.o
  c++ --coverage child.o fault.o -Wl,--wrap=syscall -Wl,--wrap=_exit -Wl,--wrap=pause "$wrap_stream" -o closure-child
  c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -I "$install/include" "$tests/application_closure_child_contract.cpp" -L "$install/lib" -Wl,-rpath,"$install/lib" -lWorkers -o child-contract
  for binary in "$run/main-reference/closure-main" "$run/child-reference/child-contract"; do
    linked=$(ldd "$binary" | awk '$1=="libWorkers.so.1" && $2=="=>" {print $3}')
    [[ -n $linked && $(realpath "$linked") == "$(realpath "$install/lib/libWorkers.so.1")" ]]
  done
  echo 'PASS: closure references compiled against exact fresh installed library'
} >> "$summary" 2>&1
phase=closure-negative-references
{
  cd "$run/main-reference"
  timeout 10s ./closure-main identity-refusal
  if [[ $mode == host ]]; then
    for case in controller-read cleanup-read post-workload-deadline; do
      timeout 35s "$root/tests/qualification/run_with_delegated_cgroup.sh" "$PWD/closure-main" "$case" "$child"
    done
  else
    echo 'LOCAL: three delegated cgroup closure references NOT RUN'
  fi
  gcov --json-format closure-main-application_closure_main_contract.gcno > gcov.log 2>&1
  cd "$run/child-reference"
  rc=0; timeout 10s ./closure-child deny-x32 || rc=$?
  [[ $rc == 57 ]] || { echo "FAIL: returning architecture reference exit=$rc"; exit 9; }
  echo 'PASS: returning architecture observation rejected (reference only)'
  rc=0; timeout 10s ./closure-child hold || rc=$?
  [[ $rc == 91 ]] || { echo "FAIL: hold cancellation reference exit=$rc"; exit 9; }
  echo 'PASS: actual pause interrupted and reference process exited'
  timeout 15s ./child-contract "$PWD/closure-child"
  gcov --json-format child.gcno > gcov.log 2>&1
} >> "$summary" 2>&1
phase=coverage-closure
bash "$root/tests/qualification/report_native_application_coverage.sh" closure "$source" "$run" "$mode" >> "$summary" 2>&1
echo 'Library coverage: historical accepted 3133/3133; not rerun. Application integration and white-box evidence separately reported.' >> "$summary"
echo 'External policy-owner deployment: NOT QUALIFIED; 05c remains open' >> "$summary"
phase=complete
exit 0
