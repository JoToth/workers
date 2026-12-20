#!/usr/bin/env bash
# Fast independent check of the native tools; not full release qualification.
set -euo pipefail
export LC_ALL=C
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
cd "$root"
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_native_tools.sh' >&2; exit 2; }
reports="$root/build/r06c-native-tools-reports"; mkdir -p "$reports"
run=$(mktemp -d "$reports/run-XXXXXXXX"); summary="$run/summary.txt"
finish(){ local rc=$?; trap - EXIT; rm -rf -- "$run/native" "$run/benchmark"; printf 'Overall: R06C-NATIVE-TOOLS-%s (exit: %d)\n' "$([[ $rc == 0 ]] && echo PASSED || echo FAILED)" "$rc" >> "$summary"; cp "$summary" "$reports/latest-summary.txt"; cat "$summary"; exit "$rc"; }
trap finish EXIT
printf 'Workers R06c native tools\nRun: %s\nScope: native tool contracts only; full release NOT QUALIFIED\n' "$run" > "$summary"
check(){ local name=$1; shift; if "$@" >"$run/$name.log" 2>&1; then printf 'PASS: %s\n' "$name" >> "$summary"; if [[ $name == qualification-summary ]]; then grep -Fx 'PASS: qualification summary contracts (including TSan kernel and case accounting)' "$run/$name.log" >> "$summary"; else grep -E '^PASS: .*contracts|^PASS: static native dependency audit|^Validated:' "$run/$name.log" >> "$summary" || true; fi; else local rc=$?; printf 'FAIL: %s (exit: %d)\n' "$name" "$rc" >> "$summary"; tail -n 40 "$run/$name.log" >> "$summary"; return "$rc"; fi; }
check integrity sha256sum -c RELEASE-SHA256.txt
check native-dependencies bash tests/qualification/check_native_dependencies.sh
check native-dependency-fixtures bash tests/release/native_operational/dependency_audit_contract.sh
check configure cmake -S tests/qualification -B "$run/native" -DCMAKE_BUILD_TYPE=Release -DWORKERS_QUALIFICATION_XML=ON
check build cmake --build "$run/native" --parallel "${WORKERS_BUILD_JOBS:-4}"
check evidence "$run/native/workers_evidence" --selftest
check retained-sanitizer-evidence bash tests/release/native_operational/r06_fix_sanitizer_replay_contract.sh "$run/native/workers_evidence" "${WORKERS_QUALIFICATION_DATA:?private qualification data required}/V1.0.0-R06-FINAL-RUNTIME-EVIDENCE-20261214.tar.gz"
check headers bash tests/release/api_compatibility_header_contract.sh "$run/native/workers_evidence" tests/compat/fixtures/reference-source.zip
check gcda bash tests/release/coverage_missing_gcda_contract.sh
check tsan-driver "$run/native/workers_tsan_messaging" --selftest
check qualification-summary bash tests/release/qualification_summary_contract.sh tests/qualification/qualification.sh "$run/native/workers_tsan_messaging"
check benchmark-contract "$run/native/workers_benchmark_report" --selftest
mkdir "$run/benchmark"; gzip -dc "${WORKERS_QUALIFICATION_DATA:?private qualification data required}/V1.0.0-R06A-PERFORMANCE-RAW.tsv.gz" > "$run/benchmark/raw.tsv"
check benchmark-archive "$run/native/workers_benchmark_report" "$run/benchmark/raw.tsv" "$run/benchmark"
cp "$run/benchmark/batches.tsv" "$run/batches.tsv"
