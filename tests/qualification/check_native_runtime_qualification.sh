#!/usr/bin/env bash
# Native R06c core integration: fresh candidate evidence, independent gates, one summary.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)"
cd "$root"
umask 077
export LC_ALL=C
reports="$root/build/r06c-native-reports"
[[ ! -L "$root/build" && ! -L "$reports" ]] || { echo "FAIL: symlinked build/report directory" >&2; exit 2; }
mkdir -p -- "$reports"
logs_base="${WORKERS_DIAGNOSTICS_DIR:-$reports}"
mkdir -p -- "$logs_base"
logs="$(mktemp -d "$(realpath -- "$logs_base")/r06c-native-XXXXXXXX")"
run="$(mktemp -d "$reports/run-XXXXXXXX")"
mkdir -p "$run/tmp"
export TMPDIR="$run/tmp"
mkdir -p "$run/cache"
run_identity="$(stat -Lc '%d:%i' -- "$run")"
summary="$logs/summary.txt"
mode=full
if [[ ${1:-} == --sanitizers-only && $# == 1 ]]; then mode=sanitizers; shift; fi
names=(integrity release installed-startup installed-callback installed-policy installed-restart installed-cause abi-api coverage asan tsan stress-smoke stress-soak)
[[ $mode != sanitizers ]] || names=(integrity asan tsan)
declare -A state codes
for name in "${names[@]}"; do state[$name]=NOT_RUN; codes[$name]=-; done
scope='13 runtime gates only; operational deployment, documentation and full interpreter-free release NOT QUALIFIED'
[[ $mode != sanitizers ]] || scope='fresh ASan/UBSan and TSan (including mandatory kernel gate) only; other runtime gates NOT RUN; full release NOT QUALIFIED'
printf 'Workers R06c native core integrated qualification\nScope: %s\nRun: %s\nLogs: %s\nUTC: %s\n' "$scope" "$run" "$logs" "$(date -u +%FT%TZ)" >"$summary"
finish() {
    local rc=$? result=FAILED tmp name
    trap - EXIT
    if [[ -n ${peak_pid:-} ]]; then touch "$run/peak.stop"; wait "$peak_pid" || true; fi
    for name in "${names[@]}"; do
        printf 'Gate: %-20s %s (exit: %s)\n' "$name" "${state[$name]}" "${codes[$name]}" >>"$summary"
        if [[ ${state[$name]} != PASS ]] && (( rc == 0 )); then rc=1; fi
    done
    if (( rc == 0 )); then result=PASSED; fi
    local label=QUALIFICATION
    [[ $mode != sanitizers ]] || label=SANITIZERS
    printf 'Overall: R06C-NATIVE-CORE-%s-%s (exit: %s)\n' "$label" "$result" "$rc" >>"$summary"
    cp "$summary" "$logs/latest-summary.txt" || rc=1
    if tmp="$(mktemp "$reports/.latest-XXXXXXXX")"; then
        cp "$summary" "$tmp" && mv -f "$tmp" "$reports/latest-summary.txt" || rc=1
    else rc=1; fi
    cat "$summary"
    printf 'Summary: %s/latest-summary.txt\n' "$reports"
    exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
jobs="${WORKERS_BUILD_JOBS:-8}"
if (( $# != 0 || EUID == 0 )) || ! [[ "$jobs" =~ ^[1-9][0-9]?$ ]] || (( jobs > 64 )); then
    echo 'FAIL: run as a normal user; no resume from older candidates; optional --sanitizers-only; WORKERS_BUILD_JOBS=1..64' >>"$summary"; exit 2
fi
if [[ "${ASAN_OPTIONS:-detect_leaks=1:halt_on_error=1}" != 'detect_leaks=1:halt_on_error=1' || "${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}" != 'halt_on_error=1:print_stacktrace=1' || "${TSAN_OPTIONS:-halt_on_error=1:history_size=7}" != 'halt_on_error=1:history_size=7' || -n ${LSAN_OPTIONS:-} ]]; then
    echo 'FAIL: default sanitizer settings required; no LSAN_OPTIONS override' >>"$summary"; exit 2
fi
export ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 TSAN_OPTIONS=halt_on_error=1:history_size=7
export WORKERS_BUILD_JOBS="$jobs" CMAKE_BUILD_PARALLEL_LEVEL="$jobs" CTEST_PARALLEL_LEVEL=1
for tool in cmake ctest gcov unzip sha256sum nm readelf ldd git flock df du tar; do
    command -v "$tool" >/dev/null || { echo "FAIL: missing $tool" >>"$summary"; exit 2; }
done
# Keep fixed-path clean builds exclusive to this runner.
exec 9>"$reports/.qualification.lock"
flock -n 9 || { echo 'FAIL: another R06c native core runner is active' >>"$summary"; exit 2; }
unset WORKERS_R03_CATCH2_SOURCE WORKERS_R03_COMPACT_DEBUG WORKERS_R03_COMPACT_TSAN WORKERS_R03_GATE_LOGS WORKERS_R03_GATE_CACHE
export WORKERS_R03_COMPACT_DEBUG=1
export WORKERS_R03_GATE_LOGS="$logs" WORKERS_R03_GATE_CACHE="$run/cache"

storage() {
    local label="$1" bytes available used
    read -r used available < <(df -B1 --output=used,avail "$root/build" | tail -1)
    bytes="$(du -sk -- "$root/build" | cut -f1)"
    printf 'Storage [%s]: filesystem-used=%s B available=%s B build=%s KiB\n' "$label" "$used" "$available" "$bytes" | tee -a "$summary"
}
# Only known generated paths from the existing qualification scripts. No globbed
# deletion of build/, report directories, source files or unrelated user builds.
cleanup() {
    local rel path
    for rel in "$@"; do
        case "$rel" in
            release-qualification|release-production-core|release-production-process|release-install|coverage|sanitize|tsan|tsan-kernel-gate|stress) ;;
            *) echo "FAIL: invalid cleanup path $rel" >&2; exit 2;;
        esac
        path="$root/build/$rel"
        [[ ! -L "$path" && ! -L "$root/build" ]] || { echo "FAIL: refusing symlink cleanup $path" >&2; exit 2; }
        if [[ -d "$path" ]]; then
            printf 'Cleanup: %s (%s KiB)\n' "$rel" "$(du -sk -- "$path" | cut -f1)" >>"$summary"
            rm -rf -- "$path" || exit 2
        fi
    done
}
# Copy test logs before deleting their object files. Never overwrite the original
# run evidence. Keep coverage reports, ABI symbol lists, and installed-consumer logs.
save_testlog() {
    local src="$1" dest="$2"
    if [[ -s "$src/Testing/Temporary/LastTest.log" ]]; then
        cp "$src/Testing/Temporary/LastTest.log" "$logs/$dest" || exit 2
    fi
}
cache_source() {
    local build="$1" candidate="$1/_deps/catch2-src"
    if [[ -z ${WORKERS_R03_CATCH2_SOURCE:-} && -f "$candidate/CMakeLists.txt" && ! -e "$run/cache/catch2-src" ]] &&
       [[ -n $(git -C "$candidate" rev-parse --verify HEAD 2>/dev/null) ]] &&
       [[ $(git -C "$candidate" rev-parse --verify HEAD 2>/dev/null) == $(git -C "$candidate" rev-parse --verify 'refs/tags/v3.7.1^{commit}' 2>/dev/null) ]] &&
       git -C "$candidate" diff --quiet HEAD --; then
        # Fresh FetchContent source from this run only; no reuse of object archives.
        mv "$candidate" "$run/cache/catch2-src" || exit 2
    fi
    if [[ -f "$run/cache/catch2-src/CMakeLists.txt" ]]; then
        export WORKERS_R03_CATCH2_SOURCE="$run/cache/catch2-src"
    fi
}
# Run-local peak disk sampling (one-second granularity, including linker output).
peak_start() {
    local stop="$run/peak.stop" peak="$logs/$1-storage.tsv"
    rm -f -- "$stop"
    (
        printf 'utc\tused_bytes\tavailable_bytes\n'
        while [[ ! -e "$stop" ]]; do
            read -r used available < <(df -B1 --output=used,avail "$root/build" | tail -1)
            printf '%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "$used" "$available"
            sleep 1
        done
    ) >"$peak" &
    peak_pid=$!
}
peak_end() {
    local name="$1"
    touch "$run/peak.stop"
    wait "$peak_pid" || true
    awk -F '\t' 'NR>1 {if($2>max)max=$2;if(NR==2||$3<min)min=$3} END {if(NR>1)printf "Storage peak: %s B used; minimum free: %s B\n",max,min}' "$logs/$name-storage.tsv" >>"$summary"
    unset peak_pid
}
runner=()
if [[ -z ${WORKERS_TEST_DELEGATED_CGROUP_ROOT:-} ]]; then runner=("$root/tests/qualification/run_with_delegated_cgroup.sh"); fi
# The status of both the command and tee is checked. Independent gates still
# execute after a failed test; dependent consumers/ABI never use stale installs.
gate() {
    local name="$1" kind="$2" rc=0; shift 2
    local log="$logs/$name.log"
    local -a pipeline
    state[$name]=RUNNING
    if [[ $(stat -Lc '%d:%i' -- "$run" 2>/dev/null || echo missing) != "$run_identity" ]]; then
        state[$name]=FAIL; codes[$name]=2
        printf 'FAIL: run directory missing or replaced before %s: %s\n' "$name" "$run" >>"$summary"
        return 2
    fi
    storage "$name-before" || exit 2
    peak_start "$name" || exit 2
    printf 'Checking %s (log: %s)\n' "$name" "$log"
    if "$@" 2>&1 | tee "$log"; then pipeline=("${PIPESTATUS[@]}"); else pipeline=("${PIPESTATUS[@]}"); fi
    rc=${pipeline[0]}; if (( rc == 0 )); then rc=${pipeline[1]}; fi
    peak_end "$name"
    storage "$name-after" || exit 2
    if [[ $(stat -Lc '%d:%i' -- "$run" 2>/dev/null || echo missing) != "$run_identity" ]]; then
        printf 'FAIL: run directory missing or replaced after %s: %s\n' "$name" "$run" >>"$summary"
        if (( rc == 0 )); then rc=2; fi
    fi
    if (( rc == 0 )) && [[ -n "$kind" ]]; then
        "$native/workers_evidence" "$kind" "$log" >"$logs/$name-evidence.log" 2>&1 || rc=$?
        cat "$logs/$name-evidence.log" >>"$summary"
    fi
    if (( rc == 0 )) && [[ "$kind" == coverage ]]; then
        "$native/workers_evidence" --policy-coverage "$root/coverage-report/COVERAGE.md" >>"$summary" 2>&1 || rc=$?
    fi
    if [[ "$kind" == asan || "$kind" == tsan ]]; then
        local testlog="$root/build/$([[ "$kind" == asan ]] && echo sanitize || echo tsan)/Testing/Temporary/LastTest.log"
        local detail_rc=0
        "$native/workers_evidence" --lasttest "$kind" "$testlog" >"$logs/$name-lasttest-evidence.log" 2>&1 || detail_rc=$?
        cat "$logs/$name-lasttest-evidence.log" >>"$summary"
        if (( detail_rc != 0 && rc == 0 )); then rc=$detail_rc; fi
        if [[ "$kind" == tsan ]]; then
            detail_rc=0
            "$native/workers_evidence" --lasttest kernel "$logs/tsan-kernel-LastTest.log" >"$logs/tsan-kernel-evidence.log" 2>&1 || detail_rc=$?
            cat "$logs/tsan-kernel-evidence.log" >>"$summary"
            if (( detail_rc != 0 && rc == 0 )); then rc=$detail_rc; fi
        fi
        if [[ -f $testlog ]]; then cp "$testlog" "$logs/$name-LastTest.log" || rc=1; else rc=1; fi
    fi
    codes[$name]=$rc
    if (( rc == 0 )); then state[$name]=PASS; else state[$name]=FAIL; fi
    printf '%s: %s (exit: %s)\n' "${state[$name]}" "$name" "$rc" >>"$summary"
    grep -E '^PASS:|^ABI |^100% tests passed|^Workers production line coverage:|^Coverage gate |^Coverage missing \.gcda audit |^Release .*PASSED' "$log" | tail -n 70 >>"$summary" || true
    if (( rc != 0 )); then
        printf 'Failure diagnostics (%s):\n' "$log" >>"$summary"
        grep -Ei '(^FAIL:|error:|FAILED|sanitizer|uncovered executable)' "$log" | tail -n 100 >>"$summary" || true
        tail -n 160 "$log" >>"$summary"
        if [[ $kind == coverage && -s "$root/coverage-report/uncovered-lines.tsv" ]] && grep -q '^Workers production line coverage:' "$log"; then
            printf 'Uncovered production lines (measured coverage run):\n' >>"$summary"
            cat "$root/coverage-report/uncovered-lines.tsv" >>"$summary"
        fi
    fi
    return "$rc"
}
# Run the focused consumers against the exact same combined Release
# install, avoiding redundant production builds and historical manifest checks.
# Subshell uses explicit status checks even when the caller captures failure.
consumers() (
    local category="$1" suite variant static_first; shift
    local package="$root/build/release-install/process/lib/cmake/Workers"
    if [[ ! -f "$package/WorkersConfig.cmake" ]]; then
        package="$(dirname "$(find "$root/build/release-install/process" -name WorkersConfig.cmake -print -quit)")"
    fi
    [[ -f "$package/WorkersConfig.cmake" ]] || exit 2
    for suite in "$@"; do
        variant=(); static_first=OFF
        if [[ $category == callback ]]; then
            [[ $suite != callback_lifecycle-static-first ]] || static_first=ON
            variant=(-DWORKERS_CALLBACK_STATIC_FIRST="$static_first")
        elif [[ $category == policy && $suite == policy_launch-* ]]; then
            [[ $suite != policy_launch-static-first ]] || static_first=ON
            variant=(-DWORKERS_POLICY_STATIC_FIRST="$static_first")
        elif [[ $category == restart ]]; then
            [[ $suite != restart_supervision-static-first ]] || static_first=ON
            variant=(-DWORKERS_RESTART_STATIC_FIRST="$static_first")
        elif [[ $category == cause ]]; then
            [[ $suite != restart_cause-static-first ]] || static_first=ON
            variant=(-DWORKERS_CAUSE_STATIC_FIRST="$static_first")
        fi
        local source="${suite%%-shared-first}"; source="${source%%-static-first}"
        cmake -S "$root/tests/process/installed_$source" -B "$run/consumer-$suite" -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR="$package" "${variant[@]}" || exit $?
        cmake --build "$run/consumer-$suite" --parallel "$jobs" || exit $?
        local -a result
        if ctest --test-dir "$run/consumer-$suite" --no-tests=error --output-on-failure -V |& tee "$logs/consumer-$suite.log"; then result=("${PIPESTATUS[@]}"); else result=("${PIPESTATUS[@]}"); fi
        (( result[0] == 0 && result[1] == 0 )) || exit 1
        save_testlog "$run/consumer-$suite" "consumer-$suite-LastTest.log"
        rm -rf -- "$run/consumer-$suite" || exit 2
    done
    case "$category" in
        startup) "$native/workers_evidence" --focused startup "$logs" ;;
        callback) "$native/workers_evidence" --focused callback "$logs" ;;
        policy)
            local launcher="$root/build/release-install/process/bin/workers_policy_launcher"
            [[ -x "$launcher" ]] || exit 2
            if "$native/workers_launcher_contract" "$launcher" |& tee "$logs/launcher-configuration.log"; then result=("${PIPESTATUS[@]}"); else result=("${PIPESTATUS[@]}"); fi
            (( result[0] == 0 && result[1] == 0 )) || exit 1
            "$native/workers_evidence" --focused policy "$logs" ;;
        restart) "$native/workers_evidence" --focused restart "$logs" ;;
        cause) "$native/workers_evidence" --focused cause "$logs" ;;
        *) exit 2 ;;
    esac
)
native_integrity() {
    sha256sum -c RELEASE-SHA256.txt || return $?
    bash "$root/tests/qualification/check_native_dependencies.sh" || return $?
    bash "$root/tests/release/native_operational/dependency_audit_contract.sh"
}
gate integrity '' native_integrity || exit $?
# Native evidence binaries are built once and reused by the focused gates.
native="$run/native"
if ! { cmake -S "$root/tests/qualification" -B "$native" -DCMAKE_BUILD_TYPE=Release && cmake --build "$native" --target workers_evidence workers_launcher_contract --parallel "$jobs"; } >"$logs/native-tools.log" 2>&1; then
    echo 'FAIL: native qualification tools build' >>"$summary"; tail -n 30 "$logs/native-tools.log" >>"$summary"; exit 2
fi

# In targeted mode, never remove unrelated runtime build products.
if [[ $mode == sanitizers ]]; then
    "$native/workers_evidence" --selftest >"$logs/evidence-selftest.log" 2>&1 || { cat "$logs/evidence-selftest.log" >>"$summary"; exit 1; }
    grep -Fx 'PASS: native evidence contracts (20/20)' "$logs/evidence-selftest.log" >>"$summary" || exit 1
    grep -Fx 'PASS: U14 phase inventory controls (6/6)' "$logs/evidence-selftest.log" >>"$summary" || exit 1
    bash "$root/tests/release/native_operational/r06_fix_sanitizer_replay_contract.sh" "$native/workers_evidence" "${WORKERS_QUALIFICATION_DATA:?private qualification data required}/V1.0.0-R06-FINAL-RUNTIME-EVIDENCE-20261214.tar.gz" >>"$summary" || exit 1
    for name in sanitize tsan tsan-kernel-gate; do
        [[ ! -e $root/build/$name && ! -L $root/build/$name ]] || { echo "FAIL: targeted sanitizer mode requires a fresh build tree ($name)" >>"$summary"; exit 2; }
    done
else
# Retain previous test logs and reports before removing fixed-path builds.
for name in sanitize tsan tsan-kernel-gate coverage stress; do save_testlog "$root/build/$name" "previous-$name-LastTest.log"; done
save_testlog "$root/build/release-qualification/tests" previous-release-LastTest.log
cleanup stress release-qualification release-production-core release-production-process release-install coverage sanitize tsan tsan-kernel-gate
if [[ -d "$root/coverage-report" ]]; then
    tar -czf "$logs/previous-coverage-report.tar.gz" -C "$root" coverage-report || exit 2
fi
storage after-initial-cleanup
release_prefix="$root/build/release-install"
gate release release "${runner[@]}" "$root/tests/qualification/release_qualification.sh" --clean || true
save_testlog "$root/build/release-qualification/tests" release-LastTest.log
cache_source "$root/build/release-qualification/tests"
cleanup release-qualification release-production-core release-production-process
if [[ ${state[release]} == PASS ]]; then
    gate installed-startup '' consumers startup automatic_reap pool_cleanup_retry receiver_stall reaping_precondition reap_recovery || true
    gate installed-callback '' consumers callback callback_lifecycle-shared-first callback_lifecycle-static-first || true
    gate installed-policy '' consumers policy policy_launch-shared-first policy_launch-static-first lifecycle_serialization || true
    gate installed-restart '' consumers restart restart_supervision-shared-first restart_supervision-static-first || true
    gate installed-cause '' consumers cause restart_cause-shared-first restart_cause-static-first || true
    gate abi-api '' "$root/tests/qualification/check_native_abi.sh" "$run/abi" "$release_prefix" "$logs/abi-evidence" "$native/workers_evidence" || true
fi
# Preserve incomplete ABI output as well as validated mode evidence.
if [[ -d "$run/abi" ]]; then
    mkdir -p "$logs/abi-partial"
    (cd "$run/abi" && find . -type f \( -name 'libWorkers.so.*.txt' -o -name 'libworkers_process.a.*.txt' -o -name results.xml -o -name LastTest.log \) -exec cp --parents -t "$logs/abi-partial" {} +) || exit 2
    rm -rf -- "$run/abi" || exit 2
fi
cleanup release-install
# Consumer build products live only in this runner's unique temporary tree.
for path in "$run"/consumer-*; do [[ ! -d "$path" ]] || rm -rf -- "$path" || exit 2; done
if [[ ${state[coverage]} != PASS ]]; then
    gate coverage coverage "$root/tests/qualification/coverage.sh" --clean || true
    save_testlog "$root/build/coverage" coverage-LastTest.log
    cache_source "$root/build/coverage"
    cleanup coverage
    if [[ -d "$root/coverage-report" ]]; then tar -czf "$logs/coverage-report.tar.gz" -C "$root" coverage-report || exit 2; fi
fi
cleanup coverage
fi
if [[ ${state[asan]} != PASS ]]; then
    gate asan asan "${runner[@]}" "$root/tests/qualification/sanitize.sh" --clean || true
    save_testlog "$root/build/sanitize" asan-LastTest.log
    cache_source "$root/build/sanitize"
fi
cleanup sanitize
if [[ ${state[tsan]} != PASS ]]; then
    gate tsan tsan "${runner[@]}" env WORKERS_R03_COMPACT_TSAN=1 "$root/tests/qualification/tsan.sh" --clean || true
    save_testlog "$root/build/tsan" tsan-LastTest.log
    save_testlog "$root/build/tsan-kernel-gate" tsan-kernel-LastTest.log
    cache_source "$root/build/tsan"
fi
cleanup tsan tsan-kernel-gate
if [[ $mode == full ]]; then
if gate stress-smoke stress-2 "${runner[@]}" "$root/tests/qualification/stress.sh" --clean 2; then
    save_testlog "$root/build/stress" stress-smoke-LastTest.log
    sha256sum "$root/build/stress/out/tests/workers_stress" "$root/build/stress/out/tests/workers_process_lifecycle_stress" >"$logs/stress-binaries.sha256" || exit 2
    stress_reuse() {
        sha256sum -c "$logs/stress-binaries.sha256" || return 1
        "${runner[@]}" "$root/tests/qualification/stress.sh" --reuse 30 || return $?
        sha256sum -c "$logs/stress-binaries.sha256" || return 1
    }
    gate stress-soak stress-30-reuse stress_reuse || true
fi
save_testlog "$root/build/stress" stress-soak-LastTest.log
cleanup stress
fi
if [[ $(stat -Lc '%d:%i' -- "$run" 2>/dev/null || echo missing) != "$run_identity" || -L "$run" ]]; then
    echo 'FAIL: disposable run directory replaced before final cleanup' >>"$summary"; exit 2
fi
printf 'Cleanup: disposable run (%s KiB)\n' "$(du -sk -- "$run" | cut -f1)" >>"$summary"
rm -rf -- "$run" || exit 2
storage final-cleanup
# The EXIT handler requires every gate to have passed.
exit 0
