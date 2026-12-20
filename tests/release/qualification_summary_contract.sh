#!/usr/bin/env bash
# Behavioral contract for fail-closed, independently evidenced qualification.
# Uses inert mock gate scripts; never invokes actual sanitizer/kernel/Release builds.
set -euo pipefail
# Isolate mock runs from the outer real qualification environment and report.
unset WORKERS_QUALIFICATION_REPORT_DIR ASAN_OPTIONS UBSAN_OPTIONS TSAN_OPTIONS LSAN_OPTIONS
unset QUALIFICATION_FAIL_GATE QUALIFICATION_FAIL_ARGUMENT QUALIFICATION_COMPACT_TEST
unset WORKERS_R03_COMPACT_DEBUG WORKERS_R03_COMPACT_TSAN WORKERS_R03_GATE_LOGS WORKERS_R03_GATE_CACHE WORKERS_R03_CATCH2_SOURCE
(( $# == 1 || $# == 2 )) || { echo 'Usage: qualification_summary_contract.sh PATH_TO_QUALIFICATION_SH [NATIVE_TSAN_DRIVER]' >&2; exit 2; }
source_script="$1"
[[ -f "$source_script" ]] || { echo "Missing $source_script" >&2; exit 2; }
tmp="$(mktemp -d)"
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/tests/qualification"
cp "$source_script" "$tmp/tests/qualification/qualification.sh"
cp "$(dirname -- "$source_script")/qualification_path.sh" "$tmp/tests/qualification/qualification_path.sh"
chmod +x "$tmp/tests/qualification/qualification.sh"
for name in coverage sanitize tsan stress release_qualification; do
  cat > "$tmp/tests/qualification/$name.sh" <<'MOCK'
#!/usr/bin/env bash
set -euo pipefail
name="${0##*/}"
printf '%s' "$name" >> "$QUALIFICATION_CONTRACT_LOG"
printf ' <%s>' "$@" >> "$QUALIFICATION_CONTRACT_LOG"
printf '\n' >> "$QUALIFICATION_CONTRACT_LOG"
if [[ ${QUALIFICATION_COMPACT_TEST:-0} == 1 ]]; then
  root=$(cd "$(dirname "$0")/../.." && pwd)
  [[ ${WORKERS_R03_COMPACT_DEBUG:-0} == 1 ]] || exit 91
  case "$name" in
    coverage.sh)
      [[ ! -e $root/build/sanitize && ! -e $root/build/coverage ]] || exit 91
      build=coverage
      mkdir -p "$root/coverage-report"
      for f in COVERAGE.md gcov-summary.txt uncovered-lines.tsv; do echo "$f" > "$root/coverage-report/$f"; done ;;
    sanitize.sh)
      [[ ! -e $root/build/coverage ]] || exit 91
      build=sanitize ;;
    tsan.sh)
      [[ ! -e $root/build/sanitize && ${WORKERS_R03_COMPACT_TSAN:-0} == 1 && -d $WORKERS_R03_GATE_LOGS && -d $WORKERS_R03_GATE_CACHE ]] || exit 91
      build=tsan ;;
    stress.sh)
      [[ ! -e $root/build/tsan ]] || exit 91
      if [[ ${*: -1} == 30 ]]; then [[ -f $root/build/stress/stress-smoke ]] || exit 91; fi
      build=stress ;;
    release_qualification.sh)
      [[ ! -e $root/build/stress ]] || exit 91
      build=release-qualification
      mkdir -p "$root/build/release-install"; echo installed > "$root/build/release-install/sentinel" ;;
  esac
  mkdir -p "$root/build/$build/Testing/Temporary"
  echo "$name ${*: -1}" > "$root/build/$build/Testing/Temporary/LastTest.log"
  if [[ "$build" == stress && ${*: -1} == 2 ]]; then touch "$root/build/stress/stress-smoke"; fi
fi
if [[ "${QUALIFICATION_FAIL_GATE:-}" == "$name" &&
      ( "${QUALIFICATION_FAIL_ARGUMENT:-}" == '' || " $* " == *" ${QUALIFICATION_FAIL_ARGUMENT} "* ) ]]; then
  echo "MOCK failure $name" >&2
  exit 65
fi
printf 'MOCK PASS %s\n' "$name"
MOCK
  chmod +x "$tmp/tests/qualification/$name.sh"
done

fail() { printf 'FAIL: %s\n' "$*" >&2; cat "$tmp/qualification.output" >&2 || :; cat "$tmp/gates.log" >&2 || :; exit 1; }
run_qualification() {
  : > "$tmp/gates.log"
  local rc=0
  QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" \
    WORKERS_SOAK_ITERATIONS=30 \
    "$tmp/tests/qualification/qualification.sh" "$@" >"$tmp/qualification.output" 2>&1 || rc=$?
  printf '%s' "$rc"
}

rc="$(run_qualification --clean all)"
[[ "$rc" == 0 ]] || fail "all returned $rc despite all mock gates succeeding"
expected_gates=$'coverage.sh <--clean>\nsanitize.sh <--clean>\ntsan.sh <--clean>\nstress.sh <--clean> <2>\nstress.sh <30>\nrelease_qualification.sh <--clean>'
[[ "$(cat "$tmp/gates.log")" == "$expected_gates" ]] || fail 'wrong gate order/arguments for all'
for marker in 'Coverage' 'ASan/UBSan' 'TSan' 'stress-smoke' 'stress-soak (30 iterations)' 'Release'; do
  grep -Fq "Qualification gate PASSED: $marker" "$tmp/qualification.output" || fail "missing successful gate marker: $marker"
done
[[ "$(tail -n 1 "$tmp/qualification.output")" == \
  'Full v1.0.0 qualification PASSED: Coverage, ASan/UBSan, TSan, stress-smoke, stress-soak, Release.' ]] ||
    fail 'missing full success summary AFTER the last gate'

# Every individual failure must prevent the full success marker AND later gates.
for row in 'coverage|-' 'sanitize|-' 'tsan|-' 'stress|2' 'stress|30' 'release_qualification|-'; do
  gate="${row%%|*}"
  argument="${row##*|}"
  [[ "$argument" == '-' ]] && argument=''
  : > "$tmp/gates.log"
  rc=0
  QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" \
    QUALIFICATION_FAIL_GATE="${gate}.sh" QUALIFICATION_FAIL_ARGUMENT="$argument" \
    WORKERS_SOAK_ITERATIONS=30 \
    "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$?
  [[ "$rc" == 65 ]] || fail "failed $gate ($argument) returned $rc instead of 65"
  ! grep -q '^Full v1.0.0 qualification PASSED:' "$tmp/qualification.output" ||
    fail "false full success after $gate failure"
  expected_count=6
  case "$gate:$argument" in
    coverage:*) expected_count=1 ;;
    sanitize:*) expected_count=2 ;;
    tsan:*) expected_count=3 ;;
    stress:2) expected_count=4 ;;
    stress:30) expected_count=5 ;;
  esac
  [[ "$(wc -l < "$tmp/gates.log")" == "$expected_count" ]] ||
    fail "later gates ran after $gate failure"
done

# Misconfigured full qualification must fail BEFORE invoking any gate.
for variable in under_soak disable_leaks weaken_ubsan weaken_tsan weaken_lsan; do
  : > "$tmp/gates.log"
  rc=0
  case "$variable" in
    under_soak)
      QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" WORKERS_SOAK_ITERATIONS=3 \
        "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$? ;;
    disable_leaks)
      QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" WORKERS_SOAK_ITERATIONS=30 \
        ASAN_OPTIONS='detect_leaks=0:halt_on_error=1' \
        "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$? ;;
    weaken_ubsan)
      QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" WORKERS_SOAK_ITERATIONS=30 \
        UBSAN_OPTIONS='halt_on_error=0' \
        "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$? ;;
    weaken_tsan)
      QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" WORKERS_SOAK_ITERATIONS=30 \
        TSAN_OPTIONS='exitcode=0' \
        "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$? ;;
    weaken_lsan)
      QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" WORKERS_SOAK_ITERATIONS=30 \
        LSAN_OPTIONS='exitcode=0' \
        "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$? ;;
  esac
  [[ "$rc" == 2 ]] || fail "unsafe full qualification settings ($variable) returned $rc instead of 2"
  [[ ! -s "$tmp/gates.log" ]] || fail "unsafe full qualification settings ($variable) started gate(s)"
  ! grep -q '^Full v1.0.0 qualification PASSED:' "$tmp/qualification.output" ||
    fail "unsafe full qualification settings ($variable) claimed full success"
done

# A standalone release must NOT print or imply complete qualification.
rc="$(run_qualification --clean release)"
[[ "$rc" == 0 ]] || fail 'standalone release failed unexpectedly'
[[ "$(cat "$tmp/gates.log")" == 'release_qualification.sh <--clean>' ]] || fail 'standalone release dispatch changed'
! grep -q 'Full v1.0.0 qualification PASSED:' "$tmp/qualification.output" ||
  fail 'standalone Release falsely claimed full qualification'

rc="$(run_qualification coverage)"
[[ "$rc" == 0 ]] || fail 'standalone coverage failed unexpectedly'
[[ "$(cat "$tmp/gates.log")" == 'coverage.sh <>' ]] || fail 'standalone Coverage dispatch changed'
! grep -q 'Full v1.0.0 qualification PASSED:' "$tmp/qualification.output" ||
  fail 'standalone Coverage falsely claimed full qualification'

# Durable evidence is mandatory, especially because ASan/TSan/soak take a long
# time. It must survive success and failure, be readable without rerunning,
# and attribute each gate's outcome and retained stdout/stderr separately.
report_dir="$tmp/persistent-reports"
: > "$tmp/gates.log"
rc=0
QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" \
  WORKERS_QUALIFICATION_REPORT_DIR="$report_dir" WORKERS_SOAK_ITERATIONS=30 \
  "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$?
[[ "$rc" == 0 ]] || fail "reporting positive test returned $rc"
[[ -f "$report_dir/latest-summary.txt" ]] || fail 'full successful run did not save its final summary'
grep -Fxq 'Workers v1.0.0 qualification report' "$report_dir/latest-summary.txt" || fail 'wrong milestone report header'
grep -Fxq 'Overall: PASSED (exit status: 0)' "$report_dir/latest-summary.txt" || fail 'wrong overall success verdict'
! grep -Fq 'v0.8.0-dev qualification' "$report_dir/latest-summary.txt" || fail 'stale milestone in successful report'
grep -Fq 'Full v1.0.0 qualification PASSED' "$report_dir/latest-summary.txt" || fail 'successful saved summary missing verdict'
for gate in 'Coverage' 'ASan/UBSan' 'TSan' 'stress-smoke' 'stress-soak' 'Release'; do
  grep -Fq "PASS $gate" "$report_dir/latest-summary.txt" || fail "summary does not identify successful $gate"
done
[[ -f "$report_dir/latest-summary.tsv" ]] || fail 'machine-readable report missing'
expected_tsv=$'gate\tstatus\texit_code\nCoverage\tPASS\t0\nASan/UBSan\tPASS\t0\nTSan\tPASS\t0\nstress-smoke\tPASS\t0\nstress-soak\tPASS\t0\nRelease\tPASS\t0'
[[ "$(cut -f1-3 "$report_dir/latest-summary.tsv")" == "$expected_tsv" ]] || fail 'incorrect six-gate success TSV'
run_count="$(find "$report_dir" -mindepth 1 -maxdepth 1 -type d -name 'run-*' | wc -l)"
[[ "$run_count" == 1 ]] || fail 'success must preserve one distinct timestamped run directory'
run_dir="$(find "$report_dir" -mindepth 1 -maxdepth 1 -type d -name 'run-*' -print -quit)"
for filename in 'coverage.log' 'asan-ubsan.log' 'tsan.log' 'stress-smoke.log' 'stress-soak.log' 'release.log'; do
  [[ -s "$run_dir/logs/$filename" ]] || fail "success lost full gate log $filename"
done

# A failed complete run must leave an explicit FAILED/SKIPPED report, its
# successful earlier gate's logs, and the original failure exit status.
: > "$tmp/gates.log"
rc=0
QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" \
  QUALIFICATION_FAIL_GATE=tsan.sh WORKERS_QUALIFICATION_REPORT_DIR="$report_dir" \
  WORKERS_SOAK_ITERATIONS=30 \
  "$tmp/tests/qualification/qualification.sh" --clean all >"$tmp/qualification.output" 2>&1 || rc=$?
[[ "$rc" == 65 ]] || fail "failed reporting run changed real gate rc to $rc"
run_count="$(find "$report_dir" -mindepth 1 -maxdepth 1 -type d -name 'run-*' | wc -l)"
[[ "$run_count" == 2 ]] || fail 'second full run overwrote first run evidence'
grep -Fq 'Full v1.0.0 qualification FAILED' "$report_dir/latest-summary.txt" || fail 'missing final failure verdict'
grep -Fq 'PASS Coverage' "$report_dir/latest-summary.txt" || fail 'failed summary lost coverage PASS'
grep -Fq 'PASS ASan/UBSan' "$report_dir/latest-summary.txt" || fail 'failed summary lost earlier PASS'
grep -Fq 'FAIL TSan' "$report_dir/latest-summary.txt" || fail 'failed summary lost failing gate'
grep -Fq 'SKIPPED stress-smoke' "$report_dir/latest-summary.txt" || fail 'failed summary must identify skipped later gate'
grep -Fq 'SKIPPED Release' "$report_dir/latest-summary.txt" || fail 'failed summary must identify skipped Release'
! grep -q '^Full v1.0.0 qualification PASSED' "$tmp/qualification.output" || fail 'failed run printed false full success'
grep -Fq 'Full v1.0.0 qualification FAILED' "$tmp/qualification.output" || fail 'failed run did not print a final summary'
[[ -f "$report_dir/latest-summary.tsv" ]] || fail 'failed report lost its machine-readable result'
grep -Fxq 'Workers v1.0.0 qualification report' "$report_dir/latest-summary.txt" || fail 'wrong milestone in failure report'
grep -Fxq 'Overall: FAILED (exit status: 65)' "$report_dir/latest-summary.txt" || fail 'wrong overall failure verdict'
! grep -Fq 'v0.8.0-dev qualification' "$report_dir/latest-summary.txt" || fail 'stale milestone in failure report'
expected_tsv=$'gate\tstatus\texit_code\nCoverage\tPASS\t0\nASan/UBSan\tPASS\t0\nTSan\tFAIL\t65\nstress-smoke\tSKIPPED\t-\nstress-soak\tSKIPPED\t-\nRelease\tSKIPPED\t-'
[[ "$(cut -f1-3 "$report_dir/latest-summary.tsv")" == "$expected_tsv" ]] || fail 'incorrect six-gate failure TSV'
echo 'PASS: full qualification evidence is durably summarized on success and failure'


# Compact mode must preserve the same six gates and report details while
# releasing build space; the failed gate remains available for diagnosis.
mkdir -p "$tmp/build/coverage/Testing/Temporary" "$tmp/build/sanitize" "$tmp/build/unrelated"
echo previous > "$tmp/build/coverage/Testing/Temporary/LastTest.log"
echo sentinel > "$tmp/build/unrelated/keep"
compact_reports="$tmp/compact-reports"
: > "$tmp/gates.log"
rc=0
QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" QUALIFICATION_COMPACT_TEST=1 \
  WORKERS_QUALIFICATION_REPORT_DIR="$compact_reports" WORKERS_SOAK_ITERATIONS=30 \
  "$tmp/tests/qualification/qualification.sh" --compact all >"$tmp/qualification.output" 2>&1 || rc=$?
[[ "$rc" == 0 ]] || fail "compact qualification returned $rc"
[[ "$(wc -l < "$tmp/gates.log")" == 6 ]] || fail 'compact qualification omitted a gate'
grep -Fxq 'Overall: PASSED (exit status: 0)' "$compact_reports/latest-summary.txt" || fail 'compact verdict missing'
compact_run="$(find "$compact_reports" -mindepth 1 -maxdepth 1 -type d -name 'run-*' -print -quit)"
[[ -f "$compact_run/logs/previous-coverage-LastTest.log" && -f "$compact_run/logs/asan-sanitize-LastTest.log" && -f "$compact_run/coverage-report/gcov-summary.txt" ]] || fail 'compact mode lost evidence'
[[ -f "$tmp/build/unrelated/keep" && -f "$tmp/build/release-install/sentinel" ]] || fail 'compact mode deleted unrelated or installed output'
for name in coverage sanitize tsan tsan-kernel-gate stress release-qualification; do [[ ! -e "$tmp/build/$name" ]] || fail "compact mode retained $name"; done
# Unsafe sanitizer settings remain fail-closed in compact mode too.
: > "$tmp/gates.log"; rc=0
QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" QUALIFICATION_COMPACT_TEST=1 \
  WORKERS_QUALIFICATION_REPORT_DIR="$compact_reports" ASAN_OPTIONS='detect_leaks=0:halt_on_error=1' \
  "$tmp/tests/qualification/qualification.sh" --compact all >"$tmp/qualification.output" 2>&1 || rc=$?
[[ "$rc" == 2 && ! -s "$tmp/gates.log" ]] || fail 'compact mode weakened sanitizer requirements'
: > "$tmp/gates.log"; rc=0
QUALIFICATION_CONTRACT_LOG="$tmp/gates.log" QUALIFICATION_COMPACT_TEST=1 \
  QUALIFICATION_FAIL_GATE=tsan.sh WORKERS_QUALIFICATION_REPORT_DIR="$compact_reports" \
  "$tmp/tests/qualification/qualification.sh" --compact all >"$tmp/qualification.output" 2>&1 || rc=$?
[[ "$rc" == 65 && "$(wc -l < "$tmp/gates.log")" == 3 ]] || fail 'compact mode did not stop at failing gate'
grep -Fq 'SKIPPED Release' "$compact_reports/latest-summary.txt" || fail 'compact failure report missing skipped gate'
[[ -f "$tmp/build/tsan/Testing/Temporary/LastTest.log" && ! -e "$tmp/build/sanitize" ]] || fail 'compact failure did not preserve failed build and release prior build'
echo 'PASS: compact qualification cleanup, evidence, stress build reuse and fail-closed controls'

# Keep the CTest group count stable: the qualification report contract also
# checks the real TSan runner's two mandatory phases with inert commands.
bash "$(dirname -- "$0")/tsan_kernel_gate_contract.sh" "$(dirname -- "$source_script")/tsan.sh"

# Verify complete case accounting without invoking a real sanitizer build.
if (( $# == 2 )); then
  "$2" --selftest > "$tmp/tsan-selftest.log" 2>&1 || { cat "$tmp/tsan-selftest.log"; exit 1; }
else
  root="$(cd "$(dirname -- "$0")/../.." && pwd -P)"
  cmake -S "$root/tests/qualification" -B "$tmp/native" -DCMAKE_BUILD_TYPE=Release -DWORKERS_QUALIFICATION_XML=ON
  cmake --build "$tmp/native" --target workers_tsan_messaging --parallel 2
  "$tmp/native/workers_tsan_messaging" --selftest > "$tmp/tsan-selftest.log" 2>&1 || { cat "$tmp/tsan-selftest.log"; exit 1; }
fi
# The negative fixture must fail internally without publishing a fake diagnostic.
if grep -Ei 'WARNING: ThreadSanitizer|FATAL: ThreadSanitizer|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:|SUMMARY: (ThreadSanitizer|AddressSanitizer|UndefinedBehaviorSanitizer)' "$tmp/tsan-selftest.log"; then
  fail 'synthetic diagnostic escaped into test output'
fi
grep -Fxq 'PASS: TSan case runner contracts (20/20)' "$tmp/tsan-selftest.log" || fail 'missing case runner contract verdict'
cat "$tmp/tsan-selftest.log"
echo 'PASS: qualification summary contracts (including TSan kernel and case accounting)' 
