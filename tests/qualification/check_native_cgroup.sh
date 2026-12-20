#!/usr/bin/env bash
# Slice 05a: raw delegated scope and old explicit-root positive control.
# Scope probe is read-only test infrastructure, not a cgroup bootstrap.
set -euo pipefail
if [[ ${1:-} == --scope-probe ]]; then
  [[ $# == 3 ]] || exit 125
  blocked() { printf 'CONTROL FAIL native-scope: %s\n' "$*" >&2; exit 125; }
  (( EUID != 0 )) || blocked 'normal user required'
  unset WORKERS_TEST_DELEGATED_CGROUP_ROOT
  member=''
  while IFS= read -r line; do
    if [[ $line == 0::/* ]]; then member=${line#0::}; break; fi
  done < /proc/self/cgroup
  [[ -n $member && $member != / && $member != *..* && $member != *\\* ]] || blocked 'no safe non-root v2 membership'
  cg="/sys/fs/cgroup$member"
  [[ -d $cg && -O $cg && -w $cg && -w $cg/cgroup.procs && -w $cg/cgroup.subtree_control ]] || blocked 'scope not owned/writable'
  [[ $(stat -f -c %T -- "$cg") == cgroup2fs ]] || blocked 'not a cgroup2 filesystem'
  [[ $(<"$cg/cgroup.type") == domain ]] || blocked 'not a domain cgroup'
  available=" $(<"$cg/cgroup.controllers") "
  enabled=" $(<"$cg/cgroup.subtree_control") "
  [[ $available == *' memory '* && $available == *' pids '* ]] || blocked 'memory/pids unavailable'
  [[ $enabled != *' memory '* || $enabled != *' pids '* ]] || blocked 'already bootstrapped'
  mapfile -t members < "$cg/cgroup.procs"
  [[ ${#members[@]} == 1 && ${members[0]} == "$$" ]] || blocked 'scope does not contain only this process'
  for entry in "$cg"/*; do [[ ! -d $entry ]] || blocked 'scope already has a child cgroup'; done
  printf 'CONTROL PASS native-scope: owned writable domain, memory/pids available, singleton member, not bootstrapped\n'
  # No mkdir, migration, controller writes or delegated-root injection.
  exec "$2" "$3" --limits
fi
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=${1:-host}
[[ $# -le 1 && ( $mode == host || $mode == --local-readonly ) ]] || { echo 'Usage: tests/qualification/check_native_cgroup.sh [--local-readonly]' >&2; exit 2; }
jobs="${WORKERS_BUILD_JOBS:-2}"
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo 'WORKERS_BUILD_JOBS must be positive' >&2; exit 2; }
report_root="$root/build/native-cgroup-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
phase=build
finish() {
  local rc=$? tmp verdict=FAILED
  trap - EXIT
  if (( rc == 0 )) && [[ $phase == complete ]]; then verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  if [[ $phase == build && -f $run/build.log ]]; then tail -n 40 "$run/build.log" >> "$summary"; fi
  printf 'Overall: %s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp="$(mktemp "$report_root/.latest-XXXXXXXX")"
  cp -- "$summary" "$tmp"; mv -f -- "$tmp" "$report_root/latest-summary.txt"
  cat -- "$summary"; exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers v1.0.0 Slice 05a Native Cgroup Bootstrap acceptance\nRun: %s\nUTC: %s\nMode: %s\nBuild log: %s/build.log\n' "$run" "$(date -u +%FT%TZ)" "$mode" "$run" > "$summary"
{
  cmake -S "$root" -B "$run/production" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=OFF \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/production" --parallel "$jobs"
  cmake --install "$run/production"
  cmake -S "$root/examples/applications/secure_sandbox" -B "$run/application" \
    -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers"
  cmake --build "$run/application" --parallel "$jobs"
} > "$run/build.log" 2>&1
printf 'Build and installed application: PASS\n' >> "$summary"
phase=contract
app="$run/application/secure_sandbox"; child="$run/application/secure_sandbox_child"
expected='distinct_cgroup=1 memory_max=67108864 pids_max=1 fork_denied=1 pids_event=1 child_reaped=1 cgroup_removed=1'
unset WORKERS_TEST_DELEGATED_CGROUP_ROOT
capture() {
  local name=$1; shift
  rc=0
  timeout 45s "$@" > "$run/$name.stdout" 2> "$run/$name.stderr" || rc=$?
  printf '%s exit=%s; stdout=[%s]; stderr=[%s]\n' "$name" "$rc" "$(cat "$run/$name.stdout")" "$(cat "$run/$name.stderr")" >> "$summary"
}
pass() { printf 'PASS %s\n' "$1" >> "$summary"; }
fail() { printf 'FAIL %s: %s\n' "$1" "$2" >> "$summary"; }
capture baseline-control "$app" "$child"
if [[ $rc == 0 && $(<"$run/baseline-control.stdout") == 'seccomp_denied=1 child_reaped=1' ]]; then
  pass baseline-control
else fail baseline-control 'installed seccomp control failed'; exit 9; fi
if [[ $mode == --local-readonly ]]; then
  if ! findmnt -n -o OPTIONS -T /sys/fs/cgroup | grep -Eq '(^|,)ro(,|$)'; then
    fail readonly-control 'requires verified read-only cgroup mount'; exit 9
  fi
  capture readonly-control "$app" "$child" --limits
  if [[ $rc == 1 && ! -s $run/readonly-control.stdout && -s $run/readonly-control.stderr ]]; then
    pass readonly-control
  else fail readonly-control 'expected fail-closed exit 1 and no success output'; exit 9; fi
  printf 'BLOCKED native-scope and explicit-root: host delegated normal-user scope required; no RED or GREEN claim for native positive test\n' >> "$summary"
  phase=environment; exit 9
fi
if (( EUID == 0 )) || ! command -v systemd-run >/dev/null 2>&1; then
  fail host-environment 'normal user with systemd-run required'; phase=environment; exit 9
fi
capture explicit-root "$root/tests/qualification/run_with_delegated_cgroup.sh" "$app" "$child" --limits
if [[ $rc == 0 && $(<"$run/explicit-root.stdout") == "$expected" ]]; then
  pass explicit-root
else fail explicit-root 'legacy delegated kernel control failed; cannot attribute RED'; phase=environment; exit 9; fi
capture native-scope systemd-run --user --scope --collect --same-dir --property=Delegate=yes -- \
  "$root/tests/qualification/check_native_cgroup.sh" --scope-probe "$app" "$child"
if ! grep -Fxq 'CONTROL PASS native-scope: owned writable domain, memory/pids available, singleton member, not bootstrapped' "$run/native-scope.stdout"; then
  fail native-scope 'raw delegated scope preconditions not established'; phase=environment; exit 9
fi
if [[ $rc == 0 && $(tail -n 1 "$run/native-scope.stdout") == "$expected" ]]; then
  pass native-scope
else
  fail native-scope 'expected native bootstrap and verified real kernel enforcement'
  # The initial RED must be the identified missing bootstrap, not a random failure.
  if [[ $rc != 1 ]] || ! grep -Fxq 'Secure Sandbox: launch not enforced; status=2 kernel errno=16' "$run/native-scope.stderr" ||
     [[ $(wc -l < "$run/native-scope.stdout") != 1 ]]; then
    phase=unexpected; exit 9
  fi
  exit 8
fi
phase=complete
