#!/usr/bin/env bash
# Slice 03 host acceptance: fresh installed probe + complete production coverage + focused TSan.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
[[ $# == 0 ]] || { echo 'Usage: tests/qualification/check_security_green.sh' >&2; exit 2; }
report_root="$root/build/security-green-reports"
mkdir -p -- "$report_root"
run="$(mktemp -d "$report_root/run-XXXXXXXX")"
summary="$run/summary.txt"
states=(SKIPPED SKIPPED SKIPPED)
statuses=(- - -)
names=(installed-security coverage focused-tsan)
finish() {
  local rc=$? verdict=FAILED tmp i
  trap - EXIT
  if (( rc == 0 )) && [[ ${states[0]} == PASS && ${states[1]} == PASS && ${states[2]} == PASS ]]; then verdict=PASSED
  elif (( rc == 0 )); then rc=1; fi
  for i in 0 1 2; do
    printf '%s %s (exit: %s; log: %s/%s.log)\n' "${states[$i]}" "${names[$i]}" "${statuses[$i]}" "$run" "${names[$i]}" >> "$summary"
    if [[ -f "$run/${names[$i]}.log" ]]; then
      grep -E '^(SUMMARY:|[0-9]+% tests passed|Workers production line coverage:|Coverage gate |Coverage missing \.gcda audit |Overall:)' "$run/${names[$i]}.log" | sed 's/^/  /' >> "$summary" || true
      if [[ ${states[$i]} == FAIL ]]; then tail -n 40 "$run/${names[$i]}.log" >> "$summary"; fi
    fi
  done
  printf 'Overall: %s (exit: %s)\n' "$verdict" "$rc" >> "$summary"
  tmp="$(mktemp "$report_root/.latest-XXXXXXXX")"
  cp -- "$summary" "$tmp"
  mv -f -- "$tmp" "$report_root/latest-summary.txt"
  cat -- "$summary"
  exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'Workers v1.0.0 Slice 03 GREEN acceptance\nRun: %s\nUTC: %s\n' "$run" "$(date -u +%FT%TZ)" > "$summary"
run_gate() {
  local i="$1" rc=0; shift
  printf 'Checking %s (log: %s/%s.log)\n' "${names[$i]}" "$run" "${names[$i]}"
  states[$i]=FAIL
  "$@" > "$run/${names[$i]}.log" 2>&1 || rc=$?
  if (( rc == 0 )); then
    if (( i == 0 || i == 2 )); then
      grep -Fxq 'SUMMARY: 16 PASS, 0 FAIL (16 required)' "$run/${names[$i]}.log" &&
      grep -Fxq 'Overall: PASSED (exit: 0; phase: complete)' "$run/${names[$i]}.log" || rc=1
    else
      grep -Fxq '100% tests passed, 0 tests failed out of 31' "$run/${names[$i]}.log" &&
      grep -Eq '^Workers production line coverage: 100\.00% \([0-9]+/[0-9]+; uncovered: 0\)$' "$run/${names[$i]}.log" &&
      grep -Fxq 'Coverage gate PASSED' "$run/${names[$i]}.log" &&
      grep -Eq '^Coverage missing \.gcda audit PASSED:' "$run/${names[$i]}.log" || rc=1
    fi
  fi
  statuses[$i]=$rc
  if (( rc == 0 )); then states[$i]=PASS; fi
  return "$rc"
}
run_gate 0 "$root/tests/qualification/check_security_config.sh"
# The unchanged coverage runner enters a delegated user scope when needed.
run_gate 1 "$root/tests/qualification/coverage.sh" --clean
run_gate 2 "$root/tests/qualification/check_security_config.sh" --tsan
