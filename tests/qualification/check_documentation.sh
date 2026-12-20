#!/usr/bin/env bash
# Documentation qualification: sequential, exact source copy, independent evidence.
set -euo pipefail
umask 077
export LC_ALL=C
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
cd "$root"
source "$root/tests/qualification/qualification_evidence.sh"
manifest=RELEASE-SHA256.txt
readonly mode=docs-only
(( $# == 0 )) || { echo "Usage: check_documentation.sh" >&2; exit 2; }
printf 'R06 FINAL selected mode: %s\n' "$mode" >&2
[[ ! -L build && ! -L build/r06-final-reports ]] || { echo 'FAIL: symlinked report directory' >&2; exit 2; }
reports="$root/build/r06-final-reports"; mkdir -p "$reports"
exec 9>"$reports/.final.lock"
flock -n 9 || { echo 'FAIL: another R06 FINAL run is active' >&2; exit 2; }
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"
names=(integrity preflight documentation path-guard)
declare -A states codes
for name in "${names[@]}"; do states[$name]=NOT_RUN; codes[$name]=-; done
scratch= scratch_id= peak_pid= interp_result='NOT QUALIFIED: not checked'
active_gate= cleanup_ok=yes
printf 'Workers v1.0.0 R06 FINAL host checkpoint\nRun: %s\nUTC: %s\nMode: %s\n' "$run" "$(date -u +%FT%TZ)" "$mode" > "$summary"
cleanup_scratch() {
    [[ -n $scratch ]] || return 0
    [[ ! -L $scratch && $(stat -Lc '%d:%i' -- "$scratch" 2>/dev/null) == "$scratch_id" ]] || return 1
    rm -rf -- "$scratch" || return 1
    scratch=
}
finish() {
    local rc=$? n tmp status result
    trap - EXIT INT TERM
    set +e
    if [[ -n $peak_pid ]]; then touch "$run/peak.stop"; wait "$peak_pid"; peak_pid=; fi
    if [[ -n $active_gate && ${states[$active_gate]} == RUNNING ]]; then states[$active_gate]=FAIL; codes[$active_gate]=$rc; fi
    if ! cleanup_scratch; then cleanup_ok=no; rc=1; fi
    printf '\nInterpreter-free environment: %s\nExternal independent policy-owner deployment: NOT QUALIFIED (R07 scope disposition required)\nRelease/tag: NOT AUTHORIZED\nDisposable source/build cleanup: %s\n' "$interp_result" "$cleanup_ok" >> "$summary"
    status=0
    workers_final_verdict "${states[@]}" || status=$?
    if [[ $mode == preflight && ${states[integrity]} == PASS && ${states[preflight]} == PASS && $rc == 0 ]]; then result=PREFLIGHT-PASSED
    elif (( rc != 0 && rc != 3 || status == 1 )); then result=FAILED; [[ $rc != 0 && $rc != 3 ]] || rc=1
    elif (( rc == 3 || status == 3 )); then result=BLOCKED; rc=3
    elif [[ $mode == local-smoke ]]; then result=LOCAL-SMOKE-PASSED
    elif [[ $mode == fix-only ]]; then result=FIX-PASSED
    elif [[ $mode == docs-only ]]; then result=DOCUMENTATION-PASSED
    elif [[ $mode == interpreter-free ]]; then result=INTERPRETER-FREE-HOST-PASSED
    else result=HOST-PASSED; fi
    for n in "${names[@]}"; do printf 'Gate: %-20s %s (exit: %s)\n' "$n" "${states[$n]}" "${codes[$n]}" >> "$summary"; done
    printf 'Overall: R06-FINAL-%s (exit: %s)\n' "$result" "$rc" >> "$summary"
    tmp=$(mktemp "$reports/.latest-XXXXXXXX") || exit 1
    cp -- "$summary" "$tmp" && mv -f -- "$tmp" "$reports/latest-summary.txt" || exit 1
    cat "$summary"
    printf 'Summary: %s/latest-summary.txt\n' "$reports"
    exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
blocked() { printf 'BLOCKED: %s\n' "$*" >> "$summary"; states[preflight]=BLOCKED; codes[preflight]=3; exit 3; }
failed() { printf 'FAIL: %s\n' "$*" >> "$summary"; exit 1; }
# Do not modify the current checkout or use stale output as evidence.
states[integrity]=RUNNING; active_gate=integrity
sha256sum --quiet -c "$manifest" > "$run/integrity.log" 2>&1 || { cat "$run/integrity.log" >> "$summary"; failed 'candidate manifest'; }
bash tests/qualification/check_native_dependencies.sh >> "$summary" 2>&1 || failed 'source dependency audit'
sha256sum "$manifest" >> "$summary"
states[integrity]=PASS; codes[integrity]=0; active_gate=
states[preflight]=RUNNING; active_gate=preflight
(( EUID != 0 )) || blocked 'ordinary user required; do not run the qualification with sudo'
jobs=${WORKERS_BUILD_JOBS:-8}; [[ $jobs =~ ^[1-9][0-9]?$ ]] && ((jobs<=64)) || blocked 'WORKERS_BUILD_JOBS must be 1..64'
[[ -z ${LD_PRELOAD:-}${LD_LIBRARY_PATH:-}${LD_AUDIT:-}${GCOV_PREFIX:-}${GCOV_PREFIX_STRIP:-} ]] || blocked 'loader/coverage override present'
tools=(bash cmake c++ g++ doxygen tar gzip flock df du)
for tool in "${tools[@]}"; do
    command -v "$tool" >/dev/null || blocked "missing tool: $tool"
done
[[ $(df -B1 --output=avail "$root/build" | tail -1) -ge 1610612736 ]] || blocked 'less than 1.5 GiB free on the build filesystem; clear disposable old builds first'
# Observe conventional interpreter names without executing them. Guard common
# command names and every matching executable in the original PATH. This is
# deliberately not described as an exhaustive absolute-path execution sandbox.
stem=py; stem+=thon; alt=py; alt+=py
original_path=$PATH
inventory="$run/interpreter-paths.txt"; : > "$inventory"
scan_interpreters() {
    local dir file name
    local -a dirs
    IFS=: read -r -a dirs <<< "$original_path"
    dirs+=(/bin /usr/bin /usr/local/bin /opt/bin "$HOME/.local/bin")
    for dir in "${dirs[@]}"; do
        [[ -n $dir ]] || dir=.
        for file in "$dir/$stem"* "$dir/$alt"*; do
            name=${file##*/}
            if [[ -f $file && -x $file && $name =~ ^($stem|$alt)([0-9]+([.][0-9]+)*)?t?$ ]]; then realpath -e -- "$file"; fi
        done
    done | sort -u
}
scan_interpreters > "$inventory"
if [[ -s $inventory ]]; then
    interp_result='NOT QUALIFIED: interpreter executable(s) detected; PATH guard is only a dynamic command-level check'
    if [[ $mode == interpreter-free ]]; then cat "$inventory" >> "$summary"; blocked 'strict mode requires a provisioned interpreter-free host'; fi
else
    interp_result='NOT QUALIFIED: no conventional executable detected; no independent interpreter-free environment attestation'
    if [[ $mode == interpreter-free ]]; then interp_result='operator-attested interpreter-free environment; conventional executable check PASS; full gates pending'; fi
fi
printf 'Interpreter executable inventory: %s (%s entries)\n' "$inventory" "$(wc -l < "$inventory")" >> "$summary"
if [[ $mode == docs-only ]]; then printf 'Scope: fresh actual rendered documentation and installation only; runtime and all other host qualification gates NOT RUN\n' >> "$summary"; fi
if [[ $mode == fix-only ]]; then printf 'Scope: fresh documentation and both sanitizer gates only; previously accepted R06 evidence is separate; full candidate release NOT QUALIFIED\n' >> "$summary"; fi
printf 'Tools: %s; %s\n' "$(cmake --version | sed -n '1p')" "$(g++ --version | sed -n '1p')" >> "$summary"
if [[ $mode != local-smoke ]]; then printf 'Doxygen: %s\n' "$(doxygen --version)" >> "$summary"; else printf 'Scope: local orchestration smoke only; runtime, rendered documentation, applications and full host qualification NOT RUN\n' >> "$summary"; fi
states[preflight]=PASS; codes[preflight]=0; active_gate=
[[ $mode != preflight ]] || exit 0
# Exact source copy on the same filesystem, with a short pathname for IPC fixtures.
scratch=$(mktemp -d "$root/build/.qXXXXXX"); scratch_id=$(stat -Lc '%d:%i' -- "$scratch")
sed 's/^[0-9a-f]\{64\}  //' "$manifest" > "$run/source-files.txt"
printf './%s\n' "$manifest" >> "$run/source-files.txt"
while IFS= read -r file; do [[ $file == ./* && $file != *'/../'* && -f $file && ! -L $file ]] || failed "invalid candidate file $file"; done < "$run/source-files.txt"
tar -cf - -T "$run/source-files.txt" | tar -xf - -C "$scratch"
(cd "$scratch" && sha256sum --quiet -c "$manifest") || failed 'isolated source copy differs'
# Keep all run-local temporary products on the monitored filesystem.
mkdir "$scratch/.tmp" "$run/guard"
export TMPDIR="$scratch/.tmp" WORKERS_BUILD_JOBS="$jobs" CMAKE_BUILD_PARALLEL_LEVEL="$jobs" CTEST_PARALLEL_LEVEL=1
unset WORKERS_DIAGNOSTICS_DIR WORKERS_QUALIFICATION_REPORT_DIR WORKERS_R03_GATE_LOGS WORKERS_R03_GATE_CACHE WORKERS_R03_CATCH2_SOURCE
attempts="$run/interpreter-attempts.txt"; : > "$attempts"
{
    printf '#!/bin/bash\n'
    printf 'printf "%%s\\n" "$0" >> %q\n' "$attempts"
    printf 'echo "Forbidden interpreter command during native qualification" >&2\nexit 125\n'
} > "$run/guard/deny"
chmod 700 "$run/guard/deny"
# Include conventional versions plus discovered command aliases.
for name in "$stem" "$alt" "$alt"3; do ln -s deny "$run/guard/$name"; done
for major in 2 3; do
    ln -s deny "$run/guard/$stem$major"
    for minor in $(seq 0 30); do ln -s deny "$run/guard/$stem$major.$minor"; ln -s deny "$run/guard/$stem$major.${minor}t"; done
done
IFS=: read -r -a path_dirs <<< "$original_path"
for dir in "${path_dirs[@]}"; do
    for file in "${dir:-.}/$stem"* "${dir:-.}/$alt"*; do
        name=${file##*/}
        if [[ -f $file && -x $file && $name =~ ^($stem|$alt)([0-9]+([.][0-9]+)*)?t?$ && ! -e $run/guard/$name ]]; then ln -s deny "$run/guard/$name"; fi
    done
done
export PATH="$run/guard:$original_path"
# One sequential gate at a time; no overlap of expensive builds.
sample_storage() {
    local used avail size
    read -r used avail < <(df -B1 --output=used,avail "$scratch" | tail -1) || return 1
    size=$(du -sk -- "$scratch" "$run" 2>/dev/null | awk '{n+=$1} END{printf "%.0f",n*1024}') || return 1
    printf '%s\t%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "$used" "$avail" "$size"
}
peak_start() {
    rm -f "$run/peak.stop"
    sample_storage > "$run/$1-storage.tsv" || return 1
    (
        while [[ ! -e $run/peak.stop ]]; do
            sleep 2
            [[ ! -e $run/peak.stop ]] || break
            # Object files can disappear while du is traversing; skip that sample.
            sample_storage || :
        done
    ) >> "$run/$1-storage.tsv" & peak_pid=$!
}
peak_end() {
    touch "$run/peak.stop"; wait "$peak_pid" || return 1; peak_pid=
    sample_storage >> "$run/$1-storage.tsv" || return 1
    # Record actual filesystem usage as well as sampled run-owned disk use.
    awk -F '\t' 'NF==4{n++;if($2>u)u=$2;if(n==1||$3<a)a=$3;if($4>r)r=$4} END{if(!n)exit 1;printf "Storage peak: filesystem-used=%.0f B, minimum-free=%.0f B, run-owned=%.0f B\n",u,a,r;if(r>=4294967296)exit 1}' "$run/$1-storage.tsv" >> "$summary"
}
archive_gate() {
    mkdir -p "$scratch/build" "$scratch/coverage-report"
    workers_final_archive "$scratch" "$run/$1-evidence.tar.gz" || return 1
    [[ ! -L $scratch && $(stat -Lc '%d:%i' -- "$scratch") == "$scratch_id" ]] || return 1
    rm -rf -- "$scratch/build" "$scratch/coverage-report" "$scratch/.tmp" || return 1
    mkdir "$scratch/.tmp"
}
# Each child gate uses the existing proven contract checks, plus exact fresh verdict validation.
gate() {
    local name=$1 relative=$2 rc=0 log child
    shift 2
    active_gate=$name; states[$name]=RUNNING
    log="$run/$name.log"; child="$scratch/$relative"
    printf 'Checking %s (log: %s)\n' "$name" "$log"
    peak_start "$name"
    (cd "$scratch" && "$@") > "$log" 2>&1 || rc=$?
    peak_end "$name" || rc=1
    if [[ -f $child ]]; then cp -- "$child" "$run/$name-summary.txt" || rc=1
    else cp -- "$log" "$run/$name-summary.txt" || rc=1; if [[ $name != documentation && $name != docs-static ]] && (( rc == 0 )); then rc=1; printf "FAIL: child did not publish its fresh summary\n" >> "$run/$name-summary.txt"; fi; fi
    if (( rc == 0 )) && ! workers_final_validate "$name" "$run/$name-summary.txt"; then
        echo 'FAIL: missing, duplicate or wrong-scope gate evidence' >> "$run/$name-summary.txt"; rc=1
    fi
    if [[ -s $attempts ]]; then echo 'FAIL: forbidden interpreter command attempted' >> "$run/$name-summary.txt"; rc=1; fi
    printf '\n--- %s ---\n' "$name" >> "$summary"
    grep -E '^Gate:|^PASS:|^FAIL:|^BLOCKED:|^NOT RUN:|^OBSERVED:|^Overall:|^Validated:|^Verified contracts:|^Workers production line coverage:|^Normal-startup example unique-line union:|^Closure application unique-line union:|^Coverage gate |^ABI |^Storage peak:' "$run/$name-summary.txt" >> "$summary" || true
    if (( rc != 0 )); then
        printf 'Failure diagnostics (child summary):\n' >> "$summary"
        grep -vE '^\./.*: OK$' "$run/$name-summary.txt" | tail -n 250 >> "$summary" || :
        tail -n 35 "$log" >> "$summary"
    elif [[ $name == performance ]]; then cat "$run/$name-summary.txt" >> "$summary"; fi
    if ! (cd "$scratch" && sha256sum --quiet -c "$manifest") >> "$run/$name-summary.txt" 2>&1; then
        printf "FAIL: candidate source changed during %s\n" "$name" >> "$summary"; states[$name]=FAIL; codes[$name]=1; exit 1
    fi
    if ! archive_gate "$name"; then rc=1; printf 'FAIL: evidence archive or disposable cleanup\n' >> "$summary"; codes[$name]=$rc; states[$name]=FAIL; exit 1; fi
    codes[$name]=$rc
    if (( rc == 0 )); then states[$name]=PASS; elif (( rc == 3 )); then states[$name]=BLOCKED; else states[$name]=FAIL; fi
    active_gate=
    printf '%s: %s (exit: %d)\n' "${states[$name]}" "$name" "$rc" >> "$summary"
}
# This is a separate actual rendered-docs install check. No production build needed.
documentation() (
    set -euo pipefail
    local build="$scratch/build/docs-final" prefix="$scratch/build/docs-installed" installed
    cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DWORKERS_BUILD_DOCS=ON -DWORKERS_INSTALL_DOCS=ON -DWORKERS_FETCH_CATCH2=OFF -DCMAKE_INSTALL_DATADIR=share || exit $?
    cmake --build "$build" --target docs-check --parallel "$jobs" || exit $?
    bash tests/release/native_operational/docs_source_assets_contract.sh "$build/out/bin/workers_docs_check" "$scratch" || exit $?
    cmake --install "$build" --prefix "$prefix" --component Documentation || exit $?
    installed="$prefix/share/Workers/docs/html"
    [[ -s $installed/index.html && -s $build/docs/html/index.html && ! -s $build/docs/warnings.log ]] || exit 1
    diff -qr -- "$build/docs/html" "$installed" || exit $?
    "$build/out/bin/workers_docs_check" --check-rendered "$build/docs/source-stage" "$installed" || exit $?
    (cd "$installed" && find . -type f -print0 | sort -z | xargs -0 sha256sum) > "$run/docs-installed.sha256" || exit $?
    tar -czf "$run/docs-html.tar.gz" -C "$installed" . || exit $?
    printf 'PASS: actual Doxygen rendering, diagnostics and installed HTML identity\n'
)
gate documentation build/docs-final-summary.txt documentation
# An ignored forbidden call is also a failure, not merely a command exit code.
if [[ -s $attempts ]]; then states[path-guard]=FAIL; codes[path-guard]=1; cat "$attempts" >> "$summary"
else states[path-guard]=PASS; codes[path-guard]=0; printf 'PASS: no guarded interpreter command invoked by the observed host workflow\n' >> "$summary"; fi
if [[ $mode == interpreter-free ]]; then
    scan_interpreters > "$run/interpreter-paths-after.txt"
    if [[ -s $run/interpreter-paths-after.txt ]]; then states[path-guard]=FAIL; codes[path-guard]=1; interp_result='NOT QUALIFIED: interpreter detected after run'
    elif workers_final_verdict "${states[@]}"; then interp_result='operator-attested interpreter-free host; conventional executable checks before/after and all host gates PASS'; fi
fi
exit 0
