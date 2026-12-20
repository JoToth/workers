#!/usr/bin/env bash
# Six ordinary application suites, one fresh combined Release install.
# No interpreter; kernel and delegated-authority deployment are separate gates.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
(( $# == 0 )) || { echo 'Usage: tests/qualification/check_application_examples.sh' >&2; exit 2; }
report_root="$root/build/r06b-examples-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
names=(parallel_task_processor process_worker_farm hierarchical_execution_system distributed_messaging integrated_distributed_application bounded_process_pipeline)
counts=(5 6 6 6 6 3)
states=(SKIPPED SKIPPED SKIPPED SKIPPED SKIPPED SKIPPED)
phase=preflight
passed=0
printf 'Workers v1.0.0 R06b installed application examples\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
finish() {
  local rc=$? i verdict=FAILED tmp
  trap - EXIT
  if (( rc == 0 && passed == 32 )) && [[ $phase == complete ]]; then verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  for i in "${!names[@]}"; do
    printf '%s: %s (expected %s contracts)\n' "${names[$i]}" "${states[$i]}" "${counts[$i]}" >> "$summary"
  done
  printf 'Verified contracts: %s/32\n' "$passed" >> "$summary"
  printf 'Scope: six application suites only; Secure Sandbox, Normal Secure Worker, kernel, external authority and full release qualification are separate.\nExternal policy-owner deployment: NOT QUALIFIED\nOverall: R06B-APPLICATION-EXAMPLES-%s (exit: %s; phase: %s)\n' "$verdict" "$rc" "$phase" >> "$summary"
  tmp="$(mktemp "$report_root/.latest-XXXXXXXX")" || exit 1
  cp -- "$summary" "$tmp" && mv -f -- "$tmp" "$report_root/latest-summary.txt" || exit 1
  if [[ $verdict == PASSED ]]; then
    tmp="$(mktemp "$report_root/.passed-XXXXXXXX")" || exit 1
    cp -- "$summary" "$tmp" && mv -f -- "$tmp" "$report_root/latest-passed-summary.txt" || exit 1
  fi
  # Disposable build/install trees are not retained; preserve logs.
  rm -rf -- "$run/library" "$run/install"
  for name in "${names[@]}"; do
    if [[ -d "$run/$name" ]]; then
      mkdir -p -- "$run/diagnostics/$name"
      for log in build.log linkage.log contract.log; do
        if [[ -f "$run/$name/$log" ]]; then mv -- "$run/$name/$log" "$run/diagnostics/$name/$log"; fi
      done
      if [[ -f "$run/$name/Testing/Temporary/LastTest.log" ]]; then cp -- "$run/$name/Testing/Temporary/LastTest.log" "$run/diagnostics/$name/LastTest.log"; fi
      rm -rf -- "$run/$name"
    fi
  done
  cat -- "$summary"
  exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
jobs="${WORKERS_BUILD_JOBS:-8}"
if [[ ! "$jobs" =~ ^[1-9][0-9]*$ ]]; then echo 'Invalid WORKERS_BUILD_JOBS' >> "$summary"; exit 2; fi
if (( EUID == 0 )); then echo 'Ordinary nonroot user required' >> "$summary"; exit 2; fi
for tool in cmake ctest c++ ldd realpath sha256sum; do
  command -v "$tool" >/dev/null || { echo "Missing $tool" >> "$summary"; exit 2; }
done
# Keep ordinary loader configuration for the test but reject environment-based
# library substitution, since this gate requires the exact fresh install.
if [[ -n ${LD_PRELOAD:-} || -n ${LD_LIBRARY_PATH:-} || -n ${LD_AUDIT:-} ]]; then
  echo 'Unset LD_PRELOAD, LD_LIBRARY_PATH and LD_AUDIT for exact installed-library regression' >> "$summary"; exit 2
fi
phase=library
{
  cmake -S "$root" -B "$run/library" -DCMAKE_BUILD_TYPE=Release \
    -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
    -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF -DWORKERS_BUILD_STRESS=OFF \
    -DWORKERS_BUILD_EXAMPLES=OFF -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
    -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_INSTALL_PREFIX="$run/install" &&
  cmake --build "$run/library" --parallel "$jobs" && cmake --install "$run/library"
} > "$run/library.log" 2>&1 || { tail -n 40 "$run/library.log" >> "$summary"; exit 1; }
expected="$(realpath -e "$run/install/lib/libWorkers.so.1")"
printf 'PASS: fresh combined Release install\n' >> "$summary"
sha256sum -- "$expected" >> "$summary"
for i in "${!names[@]}"; do
  name="${names[$i]}"; count="${counts[$i]}"
  phase="$name"; states[$i]=FAIL
  app="$run/$name"
  mkdir -p -- "$app"
  {
    cmake -G "Unix Makefiles" -S "$root/examples/applications/$name" -B "$app" \
      -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$run/install/lib/cmake/Workers" &&
    cmake --build "$app" --parallel "$jobs"
  } > "$app/build.log" 2>&1 || { tail -n 40 "$app/build.log" >> "$summary"; exit 1; }
  if [[ $name == bounded_process_pipeline ]]; then
    for target in bounded_process_pipeline bounded_process_pipeline_child; do
      link="$app/CMakeFiles/$target.dir/link.txt"
      if ! grep -Fq -- "$run/install/lib/libworkers_process.a" "$link"; then
        echo "FAIL: $target missing exact installed static archive" >> "$summary"; exit 1
      fi
    done
    printf 'PASS: %s exact installed static linkage\n' "$name" >> "$summary"
  else
  ldd -- "$app/$name" > "$app/linkage.log" 2>&1 || { cat "$app/linkage.log" >> "$summary"; exit 1; }
  mapfile -t libs < <(awk '$1 == "libWorkers.so.1" && $2 == "=>" && $3 != "not" {print $3}' "$app/linkage.log")
  # ldd path field can contain spaces. Resolve the complete path if the
  # first-token form does not match (the Linux ldd address follows the path).
  if (( ${#libs[@]} != 1 )) || [[ "${libs[0]:-}" != "$run/install/lib/libWorkers.so.1" ]]; then
    mapfile -t libs < <(sed -nE 's/^[[:space:]]*libWorkers\.so\.1 => (.*) \(0x[0-9a-fA-F]+\)$/\1/p' "$app/linkage.log")
  fi
  if (( ${#libs[@]} != 1 )) || [[ "$(realpath -e -- "${libs[0]:-}" 2>/dev/null || true)" != "$expected" ]]; then
    echo "FAIL: $name did not resolve exact fresh Workers library" >> "$summary"
    cat "$app/linkage.log" >> "$summary"; exit 1
  fi
  printf 'PASS: %s exact installed linkage\n' "$name" >> "$summary"
  fi
  if ! ctest --test-dir "$app" --no-tests=error --verbose > "$app/contract.log" 2>&1; then
    cat "$app/contract.log" >> "$summary"; exit 1
  fi
  # Preserve the original application gate assertions, not just CTest exit status.
  if [[ $(grep -c 'CONTRACT PASS ' "$app/contract.log" || true) != "$count" ]] ||
    ! grep -Fq "100% tests passed, 0 tests failed out of $count" "$app/contract.log"; then
    echo "FAIL: $name missing complete contract evidence" >> "$summary"
    cat "$app/contract.log" >> "$summary"; exit 1
  fi
  grep -E 'CONTRACT PASS |100% tests passed,' "$app/contract.log" >> "$summary"
  states[$i]=PASS; passed=$((passed + count))
  printf 'PASS: %s %s/%s\n' "$name" "$count" "$count" >> "$summary"
done
phase=complete
