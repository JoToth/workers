#!/usr/bin/env bash
# Combined installed-startup contract and fresh example-only GCOV measurement.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
report="$root/build/normal-secure-worker-systemd-coverage-reports"
mkdir -p "$report"
run=$(mktemp -d "$report/run-XXXXXXXX")
summary="$run/summary.txt"
phase=preflight
mode=host
source_install=
finish() {
  local rc=$? verdict=FAILED tmp
  trap - EXIT
  if ((rc == 0)) && [[ $phase == complete ]]; then
    if [[ $mode == host ]]; then verdict=HOST-PASSED; else verdict=LOCAL-CONTROLS-PASSED; fi
  elif ((rc == 3)); then verdict=BLOCKED
  elif ((rc == 0)); then rc=1; fi
  if [[ -f $run/build.log && $phase == build ]]; then tail -n 40 "$run/build.log" >> "$summary"; fi
  printf 'New example 100%% coverage: NOT QUALIFIED\nExternal policy-owner deployment: NOT QUALIFIED\nOverall: NORMAL-SECURE-WORKER-SYSTEMD-COVERAGE-%s (exit: %d; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp=$(mktemp "$report/.latest-XXXXXXXX")
  cp "$summary" "$tmp" && mv -f "$tmp" "$report/latest-summary.txt"
  cat "$summary"
  exit "$rc"
}
trap finish EXIT
printf 'Run: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
while (($#)); do
  case $1 in
    --controls-only) mode=local; shift ;;
    --from-install) (($# >= 2)) || exit 2; [[ -z $source_install ]] || exit 2; source_install=$(realpath -e -- "$2"); shift 2 ;;
    *) exit 2 ;;
  esac
done
printf 'Mode: %s\n' "$mode" >> "$summary"
if ((EUID == 0)); then echo 'Ordinary user required' >> "$summary"; exit 3; fi
jobs=${WORKERS_BUILD_JOBS:-2}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 2
phase=integrity
(cd "$root" && sha256sum -c RELEASE-SHA256.txt) > "$run/integrity.log" 2>&1 || { cat "$run/integrity.log" >> "$summary"; exit 1; }
echo 'PASS: accepted baseline and candidate integrity' >> "$summary"
phase=build
if [[ -n $source_install ]]; then
  printf 'Library: existing supplied installation (not rebuilt): %s\n' "$source_install" >> "$summary"
  mkdir -p "$run/install"
  cp -a -- "$source_install/lib" "$source_install/include" "$run/install/"
  cmp -- "$source_install/lib/libWorkers.so.1" "$run/install/lib/libWorkers.so.1"
else
  echo 'Library: clean Release build' >> "$summary"
  {
    cmake -S "$root" -B "$run/library" -DCMAKE_BUILD_TYPE=Release -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_FETCH_CATCH2=OFF -DCMAKE_INSTALL_PREFIX="$run/install" -DCMAKE_INSTALL_LIBDIR=lib
    cmake --build "$run/library" --parallel "$jobs"
    cmake --install "$run/library"
  } > "$run/build.log" 2>&1
fi
{
  cmake -S "$root/examples/applications/normal_secure_worker_systemd" -B "$run/application" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=g++ -DCMAKE_CXX_FLAGS="--coverage -O0 -g" -DCMAKE_EXE_LINKER_FLAGS=--coverage -DWorkers_DIR="$run/install/lib/cmake/Workers" -DCMAKE_INSTALL_PREFIX="$run/install"
  cmake --build "$run/application" --parallel "$jobs"
  cmake --install "$run/application"
} >> "$run/build.log" 2>&1
phase=linkage
app="$run/install/bin/normal_secure_worker"
payload="$run/install/libexec/workers-normal-secure-worker/normal_secure_worker_payload"
ldd "$payload" > "$run/linkage.log"
cat "$run/linkage.log" >> "$summary"
linked=$(awk '$1 == "libWorkers.so.1" && $2 == "=>" { print $3 }' "$run/linkage.log")
[[ -n $linked && $(realpath "$linked") == $(realpath "$run/install/lib/libWorkers.so.1") ]]
echo 'PASS: installed candidate Workers linkage' >> "$summary"
sha256sum "$app" "$payload" "$run/install/lib/libWorkers.so.1" >> "$summary"
phase=controls
args=()
if [[ $mode == local ]]; then args+=(--controls-only); fi
bash "$root/tests/release/normal_secure_worker_systemd/contract.sh" "$app" "${args[@]}" >> "$summary" 2>&1
if [[ $mode == host ]]; then echo 'PASS: repeated default resource-and-seccomp execution via ordinary installed entry point' >> "$summary"
else echo 'PASS: local entry-point controls only; no positive host qualification' >> "$summary"; fi
phase=direct-payload
bash "$root/tests/release/normal_secure_worker/contract.sh" "$payload" >> "$summary" 2>&1
phase=layout
bash "$root/tests/release/normal_secure_worker_systemd/installation_contract.sh" "$run/application/normal_secure_worker" "$app" >> "$summary" 2>&1
phase=coverage
bash "$root/tests/qualification/report_native_application_coverage.sh" --selftest >> "$summary" 2>&1
mapfile -t launcher_objects < <(find "$run/application/CMakeFiles/normal_secure_worker.dir" -name launcher.cpp.gcda -type f)
mapfile -t payload_objects < <(find "$run/application/CMakeFiles/normal_secure_worker_payload.dir" -name main.cpp.gcda -type f)
[[ ${#launcher_objects[@]} == 1 && ${#payload_objects[@]} == 1 ]] || { echo 'FAIL: expected fresh coverage data for both example sources' >> "$summary"; exit 1; }
for object in "${launcher_objects[0]}" "${payload_objects[0]}"; do
  [[ -s $object && -s ${object%.gcda}.gcno ]]
  (cd "$run" && gcov --json-format "$object") >> "$run/gcov.log" 2>&1 || { cat "$run/gcov.log" >> "$summary"; exit 1; }
done
bash "$root/tests/qualification/report_native_application_coverage.sh" normal "$root" "$run" >> "$summary" 2>&1
phase=complete
