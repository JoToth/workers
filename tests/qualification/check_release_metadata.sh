#!/usr/bin/env bash
# Independent release metadata contract; always report both checks and their logs.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_release_metadata.sh' >&2; exit 2; }
report_root="$root/build/release-metadata-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
printf 'Workers v1.0.0 candidate release metadata contract\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
status=0
check() {
  local name="$1" rc=0
  shift
  printf 'Checking %s (log: %s/%s.log)\n' "$name" "$run" "$name"
  "$@" > "$run/$name.log" 2>&1 || rc=$?
  if (( rc == 0 )); then
    printf 'PASS %s (exit: 0)\n' "$name" | tee -a "$summary"
  else
    printf 'FAIL %s (exit: %d)\n' "$name" "$rc" | tee -a "$summary"
    status=1
  fi
  printf '  Log: %s/%s.log\n' "$run" "$name" >> "$summary"
  if [[ "$name" == package ]]; then
    grep -E '^  (PASS|FAIL) |^SUMMARY:' "$run/$name.log" >> "$summary" || true
    if ! grep -q '^SUMMARY:' "$run/$name.log"; then tail -n 40 "$run/$name.log" >> "$summary"; fi
  else
    # Mock gate output is not actual qualification evidence. Keep it in the log.
    if (( rc != 0 )); then
      grep -m1 "^FAIL:" "$run/$name.log" >> "$summary" || tail -n 12 "$run/$name.log" >> "$summary"
    fi
  fi
}
check package bash "$root/tests/release/release_qualification_contract.sh" "$root" "$run/package-work"
check qualification-report bash "$root/tests/release/qualification_summary_contract.sh" "$root/tests/qualification/qualification.sh"
if (( status == 0 )); then echo 'Overall: PASSED' | tee -a "$summary"; else echo 'Overall: FAILED' | tee -a "$summary"; fi
tmp="$(mktemp "$report_root/.latest-XXXXXXXX")"
cp -- "$summary" "$tmp"
mv -f -- "$tmp" "$report_root/latest-summary.txt"
exit "$status"
