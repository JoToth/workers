#!/usr/bin/env bash
# Supplemental pre-tag checks; never rerun or substitute for U18 runtime gates.
set -euo pipefail
umask 077
export LC_ALL=C
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
cd "$root"
source tests/qualification/qualification_evidence.sh
all=(documentation abi-api examples sandbox performance abi-mqtt lifecycle operational)
usage() {
    echo 'Usage: tests/qualification/check_release_audit.sh [all | documentation | abi-api | examples | sandbox | performance | abi-mqtt | lifecycle | operational ...]'
    echo 'Runs selected checks sequentially on fresh manifest-only copies. Scope: supplemental gates, not final release qualification.'
}
if [[ ${1:-} == --help ]]; then usage; exit 0; fi
if (( $# == 0 )) || [[ $# == 1 && $1 == all ]]; then set -- "${all[@]}"; fi
declare -A chosen=()
for gate in "$@"; do
    case $gate in documentation|abi-api|examples|sandbox|performance|abi-mqtt|lifecycle|operational) ;; *) usage >&2; exit 2;; esac
    [[ ! -v chosen[$gate] ]] || { echo "Duplicate gate: $gate" >&2; exit 2; }
    chosen[$gate]=1
done
[[ ! -L build && ! -L build/release-audit-reports ]] || { echo 'Symlinked report directory refused' >&2; exit 2; }
reports="$root/build/release-audit-reports"
mkdir -p "$reports"
exec 9>"$reports/.lock"
flock -n 9 || { echo 'Another release audit is active' >&2; exit 2; }
run=$(mktemp -d "$reports/run-XXXXXXXX")
summary="$run/summary.txt"
tsv="$run/summary.tsv"
jobs=${WORKERS_BUILD_JOBS:-16}
scratch= scratch_id= active=
declare -A states=() codes=()
for gate in "${all[@]}"; do states[$gate]=NOT_RUN; codes[$gate]=-; done
printf 'Workers 1.0.0 supplemental release audit\nUTC: %s\nRun: %s\nJobs: %s\n' "$(date -u +%FT%TZ)" "$run" "$jobs" > "$summary"
cleanup() {
    [[ -n $scratch ]] || return 0
    [[ ! -L $scratch && $(stat -Lc '%d:%i' "$scratch" 2>/dev/null) == "$scratch_id" ]] || return 1
    rm -rf -- "$scratch" || return 1
    scratch=
}
finish() {
    local rc=$? g tmp failed=0
    trap - EXIT INT TERM
    set +e
    if [[ -n $active ]]; then states[$active]=FAIL; codes[$active]=$rc; fi
    if ! cleanup; then echo 'FAIL: disposable source cleanup' >> "$summary"; rc=1; fi
    printf 'gate\tstatus\texit_code\n' > "$tsv"
    for g in "${all[@]}"; do
        printf '%s\t%s\t%s\n' "$g" "${states[$g]}" "${codes[$g]}" >> "$tsv"
        printf '%-16s %s (exit: %s)\n' "$g" "${states[$g]}" "${codes[$g]}" >> "$summary"
        if [[ -v chosen[$g] && ${states[$g]} != PASS ]]; then failed=1; fi
    done
    if (( rc == 0 && failed )); then rc=1; fi
    printf 'Scope: selected supplemental gates only; U18 runtime not rerun.\n' >> "$summary"
    if [[ ${states[abi-mqtt]} != PASS ]]; then
        printf 'MQTT-enabled installed ABI/API gate: %s (see separate evidence when available).\n' "${states[abi-mqtt]}" >> "$summary"
    fi
    if [[ ${states[lifecycle]} != PASS ]]; then
        printf 'Focused installed lifecycle gate: %s (see separate evidence when available).\n' "${states[lifecycle]}" >> "$summary"
    fi
    if [[ ${states[operational]} != PASS ]]; then
        printf 'Installed operational gate: %s (see separate evidence when available).\n' "${states[operational]}" >> "$summary"
    fi
    printf 'Remaining separate: final ABI reference, specialized application coverage, historical replay, provenance and release authorization.\nOverall: %s (exit: %d)\n' "$([[ $rc == 0 ]] && echo PASSED || echo INCOMPLETE)" "$rc" >> "$summary"
    tmp=$(mktemp "$reports/.latest-XXXXXXXX") && cp "$summary" "$tmp" && mv -f "$tmp" "$reports/latest-summary.txt" || rc=1
    cat "$summary"
    exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
blocked() { echo "BLOCKED: $*" >> "$summary"; exit 3; }
(( EUID != 0 )) || blocked 'ordinary user required'
[[ $jobs =~ ^[1-9][0-9]?$ ]] && (( jobs <= 64 )) || blocked 'WORKERS_BUILD_JOBS must be 1..64'
[[ -z ${LD_PRELOAD:-}${LD_LIBRARY_PATH:-}${LD_AUDIT:-}${GCOV_PREFIX:-}${GCOV_PREFIX_STRIP:-} ]] || blocked 'loader/coverage override present'
for tool in cmake ctest c++ git nm readelf ldd tar gzip timeout flock; do command -v "$tool" >/dev/null || blocked "missing $tool"; done
export WORKERS_BUILD_JOBS=$jobs
sha256sum --quiet -c RELEASE-SHA256.txt || { echo 'FAIL: manifest integrity' >> "$summary"; exit 1; }
sha256sum RELEASE-SHA256.txt >> "$summary"
# Only exact regular source files listed in the manifest, not user builds or old reports.
sed 's/^[0-9a-f]\{64\}  //' RELEASE-SHA256.txt > "$run/source-files.txt"
printf './RELEASE-SHA256.txt\n' >> "$run/source-files.txt"
while IFS= read -r file; do
    [[ $file == ./* && $file != *'/../'* && $file != *'/..' && -f $file && ! -L $file ]] || { echo "FAIL: invalid source file $file" >> "$summary"; exit 1; }
done < "$run/source-files.txt"
run_gate() (
    set -e
    cd "$scratch"
    case $1 in
        documentation)
            bash tests/qualification/check_documentation.sh
            # This runner has an independent exact rendered-docs verdict.
            grep -Fxq 'PASS: actual Doxygen rendering, diagnostics and installed HTML identity' build/r06-final-reports/latest-summary.txt
            ;;
        abi-api)
            cmake -S tests/qualification -B build/audit-native -DCMAKE_BUILD_TYPE=Release
            cmake --build build/audit-native --target workers_evidence --parallel "$jobs"
            bash tests/qualification/check_native_abi.sh "$scratch/build/audit-abi" - "$scratch/build/audit-abi-evidence" "$scratch/build/audit-native/workers_evidence"
            ;;
        abi-mqtt)
            cmake -S tests/qualification -B build/audit-native -DCMAKE_BUILD_TYPE=Release
            cmake --build build/audit-native --target workers_evidence --parallel "$jobs"
            bash tests/qualification/check_native_abi.sh "$scratch/build/audit-mqtt-abi" - "$scratch/build/audit-mqtt-abi-evidence" "$scratch/build/audit-native/workers_evidence" ON |& tee build/audit-mqtt-result.log
            grep -Fxq 'PASS: epoch-1 candidate four-mode ABI inventory and installed package gate (56/56 consumer tests; MQTT ON)' build/audit-mqtt-result.log
            ;;
        lifecycle)
            cmake -S tests/qualification -B build/audit-native -DCMAKE_BUILD_TYPE=Release
            cmake --build build/audit-native --target workers_evidence --parallel "$jobs"
            bash tests/qualification/check_installed_lifecycle.sh "$scratch/build/audit-lifecycle" "$scratch/build/audit-lifecycle-evidence" "$scratch/build/audit-native/workers_evidence" |& tee build/audit-lifecycle-result.log
            workers_final_exact build/audit-lifecycle-result.log 'PASS: fresh installed lifecycle gate (30/30 CTest contracts; core and combined; MQTT OFF)'
            ;;
        operational)
            cmake -S tests/qualification -B build/audit-native -DCMAKE_BUILD_TYPE=Release
            cmake --build build/audit-native --target workers_evidence --parallel "$jobs"
            bash tests/qualification/check_deployment.sh --with-config "$scratch/build/audit-native/workers_evidence" |& tee build/audit-operational-result.log
            local_report=$(sed -n 's/^Run: //p' build/deployment-reports/latest-summary.txt)
            [[ -d $local_report && $(dirname -- "$local_report") == "$scratch/build/deployment-reports" && $(basename -- "$local_report") == run-* ]]
            cmp "$local_report/summary.txt" build/deployment-reports/latest-summary.txt
            "$scratch/build/audit-native/workers_evidence" --operational "$local_report" |& tee build/audit-operational-validator.log
            workers_final_exact build/audit-operational-validator.log 'PASS: operational installed gate (13 smoke checks + 16 configuration cases = 29/29)'
            ;;
        examples)
            bash tests/qualification/check_application_examples.sh
            workers_final_validate examples build/r06b-examples-reports/latest-summary.txt
            ;;
        sandbox)
            bash tests/qualification/run_with_delegated_cgroup.sh bash tests/qualification/check_secure_sandbox.sh
            grep -Fxq 'Overall: PASSED (exit: 0; phase: complete)' build/secure-sandbox-reports/latest-summary.txt
            ;;
        performance)
            bash tests/qualification/run_performance_baseline.sh
            workers_final_validate performance build/performance-reports/latest-summary.txt
            ;;
    esac
)
for gate in "${all[@]}"; do
    [[ -v chosen[$gate] ]] || continue
    active=$gate; rc=0
    if [[ $(df -B1 --output=avail "$root/build" | tail -1) -lt 1610612736 ]]; then
        states[$gate]=BLOCKED; codes[$gate]=3
        echo "BLOCKED: $gate: less than 1.5 GiB free before fresh build" >> "$summary"
        active=; continue
    fi
    scratch=$(mktemp -d "$root/build/.release-audit-XXXXXXXX")
    scratch_id=$(stat -Lc '%d:%i' "$scratch")
    tar -cf - -T "$run/source-files.txt" | tar -xf - -C "$scratch"
    (cd "$scratch" && sha256sum --quiet -c RELEASE-SHA256.txt)
    mkdir -p "$scratch/build" "$scratch/coverage-report" "$scratch/.tmp"
    echo "Checking $gate; log: $run/$gate.log"
    # Run shell in a separate process with its own errexit; do not rely on
    # errexit in a function whose status is tested by if/||.
    set +e
    (export TMPDIR="$scratch/.tmp"; run_gate "$gate") > "$run/$gate.log" 2>&1
    rc=$?
    set -e
    if ! (cd "$scratch" && sha256sum --quiet -c RELEASE-SHA256.txt); then rc=1; fi
    if ! workers_final_archive "$scratch" "$run/$gate-evidence.tar.gz"; then rc=1; fi
    if (( rc == 0 )); then states[$gate]=PASS
    elif (( rc == 3 )); then states[$gate]=BLOCKED
    else states[$gate]=FAIL; fi
    codes[$gate]=$rc
    printf '%s %s (exit: %s); evidence: %s\n' "$gate" "${states[$gate]}" "$rc" "$run/$gate-evidence.tar.gz" | tee -a "$summary"
    if (( rc != 0 )); then tail -n 30 "$run/$gate.log" >> "$summary"; fi
    cleanup
    active=
done
sha256sum --quiet -c RELEASE-SHA256.txt
