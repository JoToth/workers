#!/usr/bin/env bash
# Fresh integration measurement plus independent negative reference coverage.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
report="$root/build/normal-secure-worker-systemd-closure-reports"
mkdir -p "$report"
run=$(mktemp -d "$report/run-XXXXXXXX")
summary="$run/summary.txt"
phase=preflight
mode=host
source_install=
finish() {
  local rc=$? verdict=FAILED tmp qualification='NOT QUALIFIED'
  trap - EXIT
  if ((rc == 0)) && [[ $phase == complete ]]; then
    if [[ $mode == host ]]; then verdict=HOST-PASSED; qualification='100/100 host union'; else verdict=LOCAL-PASSED; fi
  elif ((rc == 3)); then verdict=BLOCKED
  elif ((rc == 0)); then rc=1; fi
  printf 'New example coverage: %s\nExternal policy-owner deployment: NOT QUALIFIED\nOverall: NORMAL-SECURE-WORKER-SYSTEMD-CLOSURE-%s (exit: %d; phase: %s)\n' "$qualification" "$verdict" "$rc" "$phase" >> "$summary"
  tmp=$(mktemp "$report/.latest-XXXXXXXX")
  cp "$summary" "$tmp" && mv -f "$tmp" "$report/latest-summary.txt"
  if [[ $verdict == HOST-PASSED ]]; then
    tmp=$(mktemp "$report/.passed-XXXXXXXX")
    cp "$summary" "$tmp" && mv -f "$tmp" "$report/latest-host-passed-summary.txt"
  fi
  cat "$summary"
  exit "$rc"
}
trap finish EXIT
printf 'Run: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
while (($#)); do
  case $1 in
    --controls-only) mode=local; shift ;;
    --from-install)
      if (($# < 2)) || [[ -n $source_install ]]; then echo 'FAIL: expected one --from-install PATH' >> "$summary"; exit 2; fi
      if ! source_install=$(realpath -e -- "$2" 2>/dev/null) || [[ ! -d $source_install/include || ! -f $source_install/lib/libWorkers.so.1 || ! -f $source_install/lib/cmake/Workers/WorkersConfig.cmake ]]; then
        printf 'BLOCKED: supplied installation missing or incomplete: %s\nNo build attempted. Use an existing trusted installation, or omit --from-install for a clean build.\n' "$2" >> "$summary"
        exit 3
      fi
      shift 2 ;;
    *) printf 'FAIL: unknown argument: %s\n' "$1" >> "$summary"; exit 2 ;;
  esac
done
printf 'Mode: %s\n' "$mode" >> "$summary"
if ((EUID == 0)); then echo 'Ordinary user required' >> "$summary"; exit 3; fi
phase=integrity
(cd "$root" && sha256sum -c RELEASE-SHA256.txt) >> "$summary" 2>&1
phase=integration
args=()
[[ $mode == host ]] || args+=(--controls-only)
[[ -z $source_install ]] || args+=(--from-install "$source_install")
set +e
"$root/tests/qualification/check_normal_secure_worker_systemd_coverage.sh" "${args[@]}" > "$run/integration-summary.txt" 2>&1
rc=$?
set -e
cat "$run/integration-summary.txt" >> "$summary"
((rc == 0)) || exit "$rc"
IFS= read -r first < "$run/integration-summary.txt"
[[ $first == 'Run: '* ]] || { echo 'FAIL: missing integration run path' >> "$summary"; exit 1; }
integration=${first#Run: }
[[ $(dirname -- "$integration") == "$root/build/normal-secure-worker-systemd-coverage-reports" && -d $integration ]] || { echo 'FAIL: unexpected integration path' >> "$summary"; exit 1; }
install="$integration/install"
phase=reference-build
mkdir "$run/reference"
(
  cd "$run/reference"
  g++ -std=c++20 -Wall -Wextra -Wpedantic --coverage -O0 -g \
    -I"$install/include" "$root/tests/release/normal_secure_worker_systemd/negative_reference.cpp" \
    -L"$install/lib" -Wl,-rpath,"$install/lib" -lWorkers -pthread \
    -Wl,--wrap=_ZN7Workers7runtime10Supervisor12start_domainENS0_12DomainHandleE \
    -Wl,--wrap=_ZN7Workers7runtime14LinuxIsolation25set_delegated_cgroup_rootENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE \
    -Wl,--wrap=_ZN7Workers7runtime14LinuxIsolation6launchENS0_12DomainHandleERKNS0_15IsolationPolicyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt6vectorISB_SaISB_EE \
    -Wl,--wrap=waitid -o reference
) > "$run/reference-build.log" 2>&1 || { cat "$run/reference-build.log" >> "$summary"; exit 1; }
ldd "$run/reference/reference" > "$run/reference-linkage.log"
linked=$(awk '$1 == "libWorkers.so.1" && $2 == "=>" { print $3 }' "$run/reference-linkage.log")
[[ -n $linked && $(realpath -- "$linked") == $(realpath -- "$install/lib/libWorkers.so.1") ]]
echo 'PASS: reference compiled against same installed library' >> "$summary"
phase=reference-controls
args=()
[[ $mode == host ]] || args+=(--controls-only)
bash "$root/tests/release/normal_secure_worker_systemd/negative_reference_contract.sh" "$run/reference/reference" "${args[@]}" >> "$summary" 2>&1
phase=closure
bash "$root/tests/qualification/report_native_application_coverage.sh" normal-selftest >> "$summary" 2>&1
(
  cd "$run/reference"
  gcov --json-format reference-negative_reference.gcda
) > "$run/reference-gcov.log" 2>&1 || { cat "$run/reference-gcov.log" >> "$summary"; exit 1; }
bash "$root/tests/qualification/report_native_application_coverage.sh" normal-closure "$root" "$integration" "$run/reference/reference-negative_reference.gcov.json.gz" "$mode" >> "$summary" 2>&1
phase=complete
