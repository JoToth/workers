#!/usr/bin/env bash
# Real installed consumer controls. Never authorizes new placement.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
report="$root/build/normal-secure-worker-reports"
mkdir -p "$report"
run=$(mktemp -d "$report/run-XXXXXXXX")
summary="$run/summary.txt"
phase=preflight
finish() {
  local rc=$? verdict=FAILED tmp
  trap - EXIT
  if ((rc == 0)) && [[ $phase == complete ]]; then verdict=CONTROLS-PASSED
  elif ((rc == 3)); then verdict=BLOCKED
  elif ((rc == 0)); then rc=1; fi
  if [[ -f $run/build.log && $phase == build ]]; then tail -n 40 "$run/build.log" >> "$summary"; fi
  printf 'External policy-owner deployment: NOT QUALIFIED\nOverall: NORMAL-SECURE-WORKER-%s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp=$(mktemp "$report/.latest-XXXXXXXX")
  cp "$summary" "$tmp" && mv -f "$tmp" "$report/latest-summary.txt"
  cat "$summary"
  exit "$rc"
}
trap finish EXIT
printf 'Run: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
[[ $# == 0 ]] || exit 2
if (( EUID == 0 )); then echo 'Ordinary user required' >> "$summary"; exit 3; fi
jobs=${WORKERS_BUILD_JOBS:-2}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 2
phase=integrity
(cd "$root" && sha256sum -c RELEASE-SHA256.txt) > "$run/integrity.log" 2>&1 || { cat "$run/integrity.log" >> "$summary"; exit 1; }
echo 'PASS: current candidate manifest integrity' >> "$summary"
phase=build
{
cmake -S "$root" -B "$run/library" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_FETCH_CATCH2=OFF -DCMAKE_INSTALL_PREFIX="$run/install" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$run/library" --parallel "$jobs"
cmake --install "$run/library"
cmake -S "$root/examples/applications/normal_secure_worker" -B "$run/application" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers" -DCMAKE_INSTALL_PREFIX="$run/install" -DCMAKE_INSTALL_BINDIR=bin -DCMAKE_INSTALL_RPATH='$ORIGIN/../lib'
cmake --build "$run/application" --parallel "$jobs"
cmake --install "$run/application"
} > "$run/build.log" 2>&1
app="$run/install/bin/normal_secure_worker"
phase=linkage
ldd "$app" > "$run/linkage.log"
cat "$run/linkage.log" >> "$summary"
linked=$(awk '$1 == "libWorkers.so.1" && $2 == "=>" { print $3 }' "$run/linkage.log")
[[ -n $linked && $(realpath "$linked") == $(realpath "$run/install/lib/libWorkers.so.1") ]]
echo 'PASS: fresh installed Workers linkage' >> "$summary"
phase=controls
bash "$root/tests/release/normal_secure_worker/contract.sh" "$app" >> "$summary" 2>&1
printf 'PASS: ordinary installed startup controls; no new authority granted\nNew application 100%% coverage: NOT QUALIFIED\n' >> "$summary"
phase=complete
