#!/usr/bin/env bash
# Independent, fail-closed v1.0.0 qualification with durable gate evidence.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)"
source "$root/tests/qualification/qualification_path.sh"
usage() {
  echo 'Usage: tests/qualification/qualification.sh [--clean] [--compact] {coverage|asan|tsan|stress-smoke|stress-soak|release|all}' >&2
  exit 2
}
clean=()
compact=0
while (( $# )); do
  case "$1" in
    --clean) clean=(--clean); shift ;;
    --compact) compact=1; shift ;;
    *) break ;;
  esac
done
(( $# == 1 )) || usage
if (( compact )) && [[ "$1" != all ]]; then
  echo '--compact requires all' >&2; exit 2
fi
case "$1" in
  coverage) exec "$root/tests/qualification/coverage.sh" "${clean[@]}" ;;
  release) exec "$root/tests/qualification/release_qualification.sh" "${clean[@]}" ;;
  asan) exec "$root/tests/qualification/sanitize.sh" "${clean[@]}" ;;
  tsan) exec "$root/tests/qualification/tsan.sh" "${clean[@]}" ;;
  stress-smoke) exec "$root/tests/qualification/stress.sh" "${clean[@]}" 2 ;;
  stress-soak) exec "$root/tests/qualification/stress.sh" "${clean[@]}" "${WORKERS_SOAK_ITERATIONS:-30}" ;;
  all) ;;
  *) usage ;;
esac

# A complete qualification needs durable independent evidence. The report
# survives --clean and keeps each run; the runner never requires a re-run just
# to learn which gate failed. By design, later gates are SKIPPED after failure.
report_root="${WORKERS_QUALIFICATION_REPORT_DIR:-$root/build/qualification-reports}"
mkdir -p -- "$report_root"
run_dir="$(mktemp -d "$report_root/run-$(date -u +%Y%m%dT%H%M%SZ)-XXXXXXXX")"
mkdir -p -- "$run_dir/logs"
readonly report_root run_dir
names=('Coverage' 'ASan/UBSan' 'TSan' 'stress-smoke' 'stress-soak' 'Release')
log_names=('coverage.log' 'asan-ubsan.log' 'tsan.log' 'stress-smoke.log' 'stress-soak.log' 'release.log')
states=('SKIPPED' 'SKIPPED' 'SKIPPED' 'SKIPPED' 'SKIPPED' 'SKIPPED')
exit_codes=('-' '-' '-' '-' '-' '-')
durations=('-' '-' '-' '-' '-' '-')
soak_iterations="${WORKERS_SOAK_ITERATIONS:-30}"

write_summary() {
  local result_rc="$1" verdict='FAILED' final_message
  local i log_path summary_tmp tsv_tmp
  local all_passed=1
  for i in "${!names[@]}"; do
    [[ "${states[$i]}" == 'PASS' ]] || all_passed=0
  done
  if (( result_rc == 0 && all_passed == 1 )); then
    verdict='PASSED'
    final_message='Full v1.0.0 qualification PASSED: Coverage, ASan/UBSan, TSan, stress-smoke, stress-soak, Release.'
  else
    final_message='Full v1.0.0 qualification FAILED: see gate statuses and saved logs above.'
  fi
  summary_tmp="$run_dir/summary.txt.tmp"
  tsv_tmp="$run_dir/summary.tsv.tmp"
  {
    printf 'Workers v1.0.0 qualification report\n'
    printf 'Run directory: %s\n' "$run_dir"
    printf 'Overall: %s (exit status: %s)\n' "$verdict" "$result_rc"
    printf 'Soak repetitions: %s\n' "$soak_iterations"
    if (( compact )); then printf 'Storage mode: compact (sequential builds; evidence retained)\n'; fi
    printf 'ASan leak detection and fail-fast sanitizer diagnostics: required for full qualification\n'
    for i in "${!names[@]}"; do
      log_path='-'
      if [[ "${states[$i]}" != 'SKIPPED' ]]; then log_path="$run_dir/logs/${log_names[$i]}"; fi
      printf '%s %s (exit: %s, seconds: %s, log: %s)\n' \
        "${states[$i]}" "${names[$i]}" "${exit_codes[$i]}" "${durations[$i]}" "$log_path"
    done
    printf 'Machine-readable: %s/summary.tsv\n' "$run_dir"
    printf '%s\n' "$final_message"
  } > "$summary_tmp" || return 1
  {
    printf 'gate\tstatus\texit_code\tduration_seconds\tlog\n'
    for i in "${!names[@]}"; do
      log_path='-'
      if [[ "${states[$i]}" != 'SKIPPED' ]]; then log_path="logs/${log_names[$i]}"; fi
      printf '%s\t%s\t%s\t%s\t%s\n' \
        "${names[$i]}" "${states[$i]}" "${exit_codes[$i]}" "${durations[$i]}" "$log_path"
    done
  } > "$tsv_tmp" || return 1
  mv -f -- "$summary_tmp" "$run_dir/summary.txt" || return 1
  mv -f -- "$tsv_tmp" "$run_dir/summary.tsv" || return 1
  cp -f -- "$run_dir/summary.txt" "$report_root/latest-summary.txt" || return 1
  cp -f -- "$run_dir/summary.tsv" "$report_root/latest-summary.tsv" || return 1
  cat -- "$run_dir/summary.txt" || return 1
}

on_exit() {
  local original_rc="$1"
  trap - EXIT
  local state
  if (( original_rc == 0 )); then
    for state in "${states[@]}"; do
      [[ "$state" == PASS ]] || original_rc=1
    done
  fi
  if ! write_summary "$original_rc"; then
    echo "ERROR: qualification evidence report could not be saved in $run_dir" >&2
    if (( original_rc == 0 )); then original_rc=1; fi
  fi
  exit "$original_rc"
}
trap 'on_exit "$?"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Full qualification must be fail-closed: >=30 soak iterations and leak checks
# active. Reject weakened settings before starting any expensive gate.
if ! [[ "$soak_iterations" =~ ^[1-9][0-9]{0,3}$ ]] ||
   (( 10#$soak_iterations < 30 || 10#$soak_iterations > 1000 )); then
  echo 'Full qualification requires WORKERS_SOAK_ITERATIONS=30..1000' >&2
  exit 2
fi
# Pin full-run sanitizer settings; arbitrary overrides can suppress errors,
# change diagnostic exit status, or turn off leak detection. Individual gates
# remain available for diagnostic runs with custom options.
if [[ "${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1}" != 'detect_leaks=1:halt_on_error=1' ||
      "${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" != 'halt_on_error=1:print_stacktrace=1' ||
      "${TSAN_OPTIONS:-halt_on_error=1:history_size=7}" != 'halt_on_error=1:history_size=7' ||
      -n "${LSAN_OPTIONS:-}" ]]; then
  echo 'Full qualification requires default ASan/UBSan/TSan options and no LSAN_OPTIONS override' >&2
  exit 2
fi
export ASAN_OPTIONS='detect_leaks=1:halt_on_error=1'
export UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1'
export TSAN_OPTIONS='halt_on_error=1:history_size=7'

run_gate() {
  local index="$1" start_time rc duration
  shift
  states[$index]='RUNNING'
  start_time="$(date +%s)"
  # Retain exact stdout+stderr while streaming progress; preserve the real
  # gate exit status (pipefail also makes tee failures fail closed).
  if "$@" 2>&1 | tee -- "$run_dir/logs/${log_names[$index]}"; then
    rc=0
  else
    rc=$?
  fi
  duration=$(( $(date +%s) - start_time ))
  exit_codes[$index]="$rc"
  durations[$index]="$duration"
  if (( rc == 0 )); then
    states[$index]='PASS'
    if [[ "${names[$index]}" == stress-soak ]]; then
      printf 'Qualification gate PASSED: stress-soak (%s iterations)\n' "$soak_iterations"
    else
      printf 'Qualification gate PASSED: %s\n' "${names[$index]}"
    fi
  else
    states[$index]='FAIL'
    printf 'Qualification gate FAILED: %s (exit %s, log: %s)\n' \
      "${names[$index]}" "$rc" "$run_dir/logs/${log_names[$index]}" >&2
  fi
  return "$rc"
}

# Compact mode keeps the same six real qualification gates and evidence
# validators. Only generated build products are disposable. Do not remove a
# failed gate's build, prior report directories or installed release output.
compact_paths=(coverage sanitize tsan tsan-kernel-gate stress release-qualification release-install release-production-core release-production-process)
compact_remove() {
  local label="$1" rel path src dest known report_real catch_real=''
  shift
  report_real=$(realpath -m -- "$run_dir") || return 2
  if [[ -n ${WORKERS_R03_CATCH2_SOURCE:-} ]]; then
    catch_real=$(realpath -m -- "$WORKERS_R03_CATCH2_SOURCE") || return 2
  fi
  [[ ! -L "$root/build" ]] || { echo 'Compact: refusing symlinked build tree' >&2; return 2; }
  for rel in "$@"; do
    known=0
    for path in "${compact_paths[@]}"; do [[ "$rel" != "$path" ]] || known=1; done
    (( known )) || return 2
    path="$root/build/$rel"
    [[ ! -L "$path" ]] || { echo "Compact: refusing symlink $path" >&2; return 2; }
    if [[ "$report_real" == "$path" || "$report_real" == "$path/"* ||
          "$catch_real" == "$path" || "$catch_real" == "$path/"* ]]; then
      echo "Compact: refusing to remove evidence or configured Catch2 source in $path" >&2; return 2
    fi
  done
  for rel in "$@"; do
    path="$root/build/$rel"
    [[ -d "$path" ]] || continue
    # Keep CTest detail logs in the actual timestamped report before cleanup.
    for src in "$path/Testing/Temporary/LastTest.log" "$path/tests/Testing/Temporary/LastTest.log" "$path"/ctest-*.log; do
      [[ -f "$src" ]] || continue
      dest="$run_dir/logs/$label-$rel-${src##*/}"
      cp -- "$src" "$dest" || return 2
    done
    printf 'Compact cleanup [%s]: %s\n' "$label" "$rel"
    rm -rf -- "$path" || return 2
  done
  df -h -- "$root/build" || return 2
}
if (( compact )); then
  # TSan's existing compact branch builds the mandatory kernel phase first,
  # archives LastTest.log, removes that build, then configures instrumented TSan.
  export WORKERS_R03_COMPACT_DEBUG=1
  export WORKERS_R03_GATE_LOGS="$run_dir/logs"
  export WORKERS_R03_GATE_CACHE="$run_dir/cache"
  mkdir -p -- "$WORKERS_R03_GATE_CACHE"
  unset WORKERS_R03_COMPACT_TSAN
  compact_remove previous "${compact_paths[@]}" || exit $?
fi

run_gate 0 "$root/tests/qualification/coverage.sh" "${clean[@]}" || exit $?
if (( compact )); then
  mkdir -p -- "$run_dir/coverage-report"
  for name in COVERAGE.md gcov-summary.txt uncovered-lines.tsv; do
    cp -- "$root/coverage-report/$name" "$run_dir/coverage-report/$name" || exit $?
  done
  compact_remove coverage coverage || exit $?
fi
run_gate 1 "$root/tests/qualification/sanitize.sh" "${clean[@]}" || exit $?
if (( compact )); then
  compact_remove asan sanitize || exit $?
  run_gate 2 env WORKERS_R03_COMPACT_TSAN=1 "$root/tests/qualification/tsan.sh" "${clean[@]}" || exit $?
  compact_remove tsan tsan tsan-kernel-gate || exit $?
else
  run_gate 2 "$root/tests/qualification/tsan.sh" "${clean[@]}" || exit $?
fi
run_gate 3 "$root/tests/qualification/stress.sh" "${clean[@]}" 2 || exit $?
# Reuse the stress build already cleaned by stress-smoke when --clean is set.
run_gate 4 "$root/tests/qualification/stress.sh" "$soak_iterations" || exit $?
if (( compact )); then compact_remove stress stress || exit $?; fi
run_gate 5 "$root/tests/qualification/release_qualification.sh" "${clean[@]}" || exit $?
if (( compact )); then
  compact_remove release release-qualification release-production-core release-production-process || exit $?
  rm -rf -- "$WORKERS_R03_GATE_CACHE"
fi
